#include <xrpl/tx/transactors/lending/LoanBrokerCoverWithdraw.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

bool
LoanBrokerCoverWithdraw::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!checkLendingProtocolDependencies(ctx.rules, ctx.tx))
        return false;

    return !ctx.tx.isFieldPresent(sfCredentialIDs) ||
        (ctx.rules.enabled(featureCredentials) && ctx.rules.enabled(fixCleanup3_4_0));
}

NotTEC
LoanBrokerCoverWithdraw::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfLoanBrokerID] == beast::kZero)
        return temINVALID;

    auto const dstAmount = ctx.tx[sfAmount];
    if (dstAmount <= beast::kZero)
        return temBAD_AMOUNT;

    if (!isLegalNet(dstAmount))
        return temBAD_AMOUNT;

    if (auto const destination = ctx.tx[~sfDestination])
    {
        if (*destination == beast::kZero)
        {
            return temMALFORMED;
        }
    }

    if (auto const err = credentials::checkFields(ctx.tx, ctx.rules, ctx.j); !isTesSuccess(err))
        return err;

    return tesSUCCESS;
}

TER
LoanBrokerCoverWithdraw::preclaim(PreclaimContext const& ctx)
{
    auto const fix320Enabled = ctx.view.rules().enabled(fixCleanup3_2_0);
    auto const fix330Enabled = ctx.view.rules().enabled(fixCleanup3_3_0);
    auto const fix340Enabled = ctx.view.rules().enabled(fixCleanup3_4_0);
    auto const lendingFixEnabled = ctx.view.rules().enabled(fixLendingProtocolV1_2);
    auto const& tx = ctx.tx;

    auto const account = tx[sfAccount];
    auto const brokerID = tx[sfLoanBrokerID];
    auto const amount = tx[sfAmount];

    auto const dstAcct = tx[~sfDestination].value_or(account);

    if (isPseudoAccount(ctx.view, dstAcct))
    {
        JLOG(ctx.j.warn()) << "Trying to withdraw into a pseudo-account.";
        return tecPSEUDO_ACCOUNT;
    }
    auto const sleBroker = ctx.view.read(keylet::loanBroker(brokerID));
    if (!sleBroker)
    {
        JLOG(ctx.j.warn()) << "LoanBroker does not exist.";
        return tecNO_ENTRY;
    }
    if (account != sleBroker->at(sfOwner))
    {
        JLOG(ctx.j.warn()) << "Account is not the owner of the LoanBroker.";
        return tecNO_PERMISSION;
    }
    auto const vault = ctx.view.read(keylet::vault(sleBroker->at(sfVaultID)));
    if (!vault)
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.fatal()) << "Vault is missing for Broker " << brokerID;
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    auto const vaultAsset = vault->at(sfAsset);
    if (amount.asset() != vaultAsset)
        return tecWRONG_ASSET;

    // Post-fixLendingProtocolV1_2: cover can be paid out only to the submitter
    // or returned to the asset's issuer. XRP has no issuer account, so XRP
    // cover pays out only to the submitter. Checked before credentials,
    // authorization and freeze, so the result does not depend on them.
    if (lendingFixEnabled && dstAcct != account && dstAcct != vaultAsset.getIssuer())
    {
        JLOG(ctx.j.debug()) << "LoanBrokerCoverWithdraw: third-party destination is not allowed.";
        return tecNO_PERMISSION;
    }

    STAmount roundedAmount{amount};
    if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
    {
        // FixedPrecision outflows are rounded at the posterior exponent here
        // instead of going through canApplyToBrokerCover: the live
        // CoverAvailable scale it uses would reject a re-fining withdrawal as
        // sub-ULP.
        roundedAmount = debitToPosteriorBrokerCoverScale(
            vault, sleBroker, amount, Number::RoundingMode::TowardsZero);
        if (roundedAmount == beast::kZero)
        {
            JLOG(ctx.j.warn()) << "LoanBrokerCoverWithdraw: withdraw amount: " << amount
                               << " is zero at loan broker scale";
            return tecPRECISION_LOSS;
        }
    }
    else
    {
        if (auto const ret = canApplyToBrokerCover(
                ctx.view, sleBroker, vaultAsset, roundedAmount, ctx.j, "LoanBrokerCoverWithdraw"))
            return ret;
    }

    // The broker's pseudo-account is the source of funds.
    auto const pseudoAccountID = sleBroker->at(sfAccount);
    // Post-fixCleanup3_2_0: cover withdraw is a recovery path that bypasses
    // the lsfMPTCanTransfer flag check, so an issuer cannot trap a broker's
    // first-loss capital. Other transferability checks (IOU NoRipple, freeze,
    // requireAuth) still apply.
    auto const waive = fix320Enabled ? WaiveMPTCanTransfer::Yes : WaiveMPTCanTransfer::No;
    if (auto const ret = canTransfer(ctx.view, vaultAsset, pseudoAccountID, dstAcct, waive))
        return ret;

    // Validate credentials (if any) before canWithdraw, since canWithdraw may
    // call credentials::authorizedDepositPreauth which assumes credentials
    // already exist.
    if (auto const err = credentials::valid(ctx.tx, ctx.view, account, ctx.j); !isTesSuccess(err))
        return err;

    // Withdrawal to a 3rd party destination account is essentially a transfer.
    // Enforce all the usual asset transfer checks. Under fixLendingProtocolV1_2
    // only the asset's issuer reaches this branch.
    AuthType authType = AuthType::WeakAuth;
    if (account != dstAcct)
    {
        // Check the amount actually sent: on FixedPrecision it is the rounded
        // amount, not sfAmount.
        if (auto const ret = canWithdraw(
                ctx.view,
                account,
                dstAcct,
                roundedAmount,
                tx.isFieldPresent(sfDestinationTag),
                tx[~sfCredentialIDs]))
            return ret;

        // The destination account must have consented to receive the asset by
        // creating a RippleState or MPToken
        authType = AuthType::StrongAuth;
    }

    // Destination MPToken must exist (if asset is an MPT)
    if (auto const ter = requireAuth(ctx.view, vaultAsset, dstAcct, authType))
        return ter;

    // A payout to another account transfers the submitter's cover, so the
    // submitter must be authorized to hold the asset, as a Payment checks its
    // sender. Legacy refuses an unauthorized MPToken and a missing one. A
    // payout to the issuer only returns the asset, so it is not checked.
    if (lendingFixEnabled && account != dstAcct && dstAcct != vaultAsset.getIssuer())
    {
        if (auto const ter = requireAuth(ctx.view, vaultAsset, account, AuthType::Legacy);
            !isTesSuccess(ter))
            return ter;
    }

    if (fix340Enabled && account == dstAcct && !holdingExists(ctx.view, dstAcct, vaultAsset))
    {
        if (auto const ter = canAddHolding(ctx.view, vaultAsset); !isTesSuccess(ter))
            return ter;
    }

    if (fix330Enabled)
    {
        if (auto const ret =
                checkWithdrawFreeze(ctx.view, pseudoAccountID, account, dstAcct, vaultAsset))
            return ret;
    }
    else
    {  // Check for freezes, unless sending directly to the issuer
        if (dstAcct != vaultAsset.getIssuer())
        {
            // Cannot send a frozen Asset
            if (auto const ret = checkFrozen(ctx.view, pseudoAccountID, vaultAsset))
                return ret;
            // Destination account cannot receive if asset is deep frozen
            if (auto const ret = checkDeepFrozen(ctx.view, dstAcct, vaultAsset))
                return ret;
        }
    }

    auto const coverAvail = sleBroker->at(sfCoverAvailable);
    // Cover Rate is in 1/10 bips units
    auto const currentDebtTotal = sleBroker->at(sfDebtTotal);
    auto const minimumCover = [&] {
        if (fix320Enabled)
        {
            return minimumBrokerCover(
                currentDebtTotal, TenthBips32{sleBroker->at(sfCoverRateMinimum)}, vault);
        }

        // Always round the minimum required up.
        // Applies to `tenthBipsOfValue` as well as `roundToAsset`.
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        return roundToAsset(
            vaultAsset,
            tenthBipsOfValue(currentDebtTotal, TenthBips32(sleBroker->at(sfCoverRateMinimum))),
            scale(currentDebtTotal, vaultAsset));
    }();
    if (coverAvail < roundedAmount)
        return tecINSUFFICIENT_FUNDS;
    if ((coverAvail - roundedAmount) < minimumCover)
        return tecINSUFFICIENT_FUNDS;

    auto const freezeHandling = fix330Enabled && dstAcct == vaultAsset.getIssuer()
        ? FreezeHandling::IgnoreFreeze
        : FreezeHandling::ZeroIfFrozen;

    if (accountHolds(
            ctx.view,
            pseudoAccountID,
            vaultAsset,
            freezeHandling,
            AuthHandling::ZeroIfUnauthorized,
            ctx.j) < roundedAmount)
        return tecINSUFFICIENT_FUNDS;

    return tesSUCCESS;
}

TER
LoanBrokerCoverWithdraw::doApply()
{
    auto const& tx = ctx_.tx;

    auto const brokerID = tx[sfLoanBrokerID];
    auto const requestedAmount = tx[sfAmount];
    auto const dstAcct = tx[~sfDestination].value_or(accountID_);

    auto const broker = view().peek(keylet::loanBroker(brokerID));
    if (!broker)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const vault = view().read(keylet::vault(broker->at(sfVaultID)));
    if (!vault)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const vaultAsset = vault->at(sfAsset);
    auto const amount = getVaultVersion(vault) == VaultVersion::FixedPrecision
        ? debitToPosteriorBrokerCoverScale(
              vault, broker, requestedAmount, Number::RoundingMode::TowardsZero)
        : requestedAmount;

    auto const brokerPseudoID = *broker->at(sfAccount);

    // Decrease the LoanBroker's CoverAvailable by Amount
    broker->at(sfCoverAvailable) -= amount;
    view().update(broker);

    associateAsset(*broker, vaultAsset);

    return doWithdraw(
        ctx_.getApplyViewContext(),
        accountID_,
        dstAcct,
        brokerPseudoID,
        preFeeBalance_,
        amount,
        amount,
        j_);
}

void
LoanBrokerCoverWithdraw::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanBrokerCoverWithdraw::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
