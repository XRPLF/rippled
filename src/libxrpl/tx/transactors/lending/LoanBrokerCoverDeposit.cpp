#include <xrpl/tx/transactors/lending/LoanBrokerCoverDeposit.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Zero.h>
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
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

bool
LoanBrokerCoverDeposit::checkExtraFeatures(PreflightContext const& ctx)
{
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

NotTEC
LoanBrokerCoverDeposit::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfLoanBrokerID] == beast::kZero)
        return temINVALID;

    auto const dstAmount = ctx.tx[sfAmount];
    if (dstAmount <= beast::kZero)
        return temBAD_AMOUNT;

    if (!isLegalNet(dstAmount))
        return temBAD_AMOUNT;

    return tesSUCCESS;
}

TER
LoanBrokerCoverDeposit::preclaim(PreclaimContext const& ctx)
{
    auto const fix320Enabled = ctx.view.rules().enabled(fixCleanup3_2_0);
    auto const fix330Enabled = ctx.view.rules().enabled(fixCleanup3_3_0);
    auto const& tx = ctx.tx;

    auto const account = tx[sfAccount];
    auto const brokerID = tx[sfLoanBrokerID];
    auto const amount = tx[sfAmount];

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

    auto const pseudoAccountID = sleBroker->at(sfAccount);
    // Cannot transfer a non-transferable Asset
    if (auto const ret = canTransfer(ctx.view, vaultAsset, account, pseudoAccountID))
        return ret;

    if (fix330Enabled)
    {
        if (auto const ret = checkDepositFreeze(ctx.view, account, pseudoAccountID, vaultAsset))
            return ret;
    }
    else
    {
        if (auto const ret = checkFrozen(ctx.view, account, vaultAsset))
            return ret;

        if (auto const ret = checkDeepFrozen(ctx.view, pseudoAccountID, vaultAsset))
            return ret;
    }

    // Cannot transfer unauthorized asset
    if (auto const ret = requireAuth(ctx.view, vaultAsset, account, AuthType::StrongAuth))
        return ret;

    // Deposit must round the amount Downward to cover scale and then reuse that rounded
    // value for the actual transfer in doApply — otherwise implicit round-to-nearest during
    // `sfCoverAvailable  +=` could credit the broker more than the depositor paid  Computing it
    // here in preclaim lets  us reject sub-cover-scale dust early with tecPRECISION_LOSS instead of
    // failing only in  doApply.
    auto const roundedAmount = [&] -> STAmount {
        if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
        {
            // Cover deposit is an inflow to CoverAvailable, so it must floor
            // the sum, not just the delta.
            return creditToPosteriorBrokerCoverScale(
                vault, sleBroker, amount, Number::RoundingMode::Downward);
        }
        if (!fix320Enabled)
            return STAmount{amount};

        return roundToScale(
            amount,
            scale(sleBroker->at(sfCoverAvailable), vaultAsset),
            Number::RoundingMode::Downward);
    }();

    // fixCleanup3_2_0 is enabled on the network, so this also covers the
    // FixedPrecision zero-credit case.
    if (fix320Enabled && roundedAmount <= beast::kZero)
    {
        JLOG(ctx.j.warn()) << "LoanBrokerCoverDeposit: deposit amount: " << amount
                           << " is zero or negative at loan broker scale";
        return tecPRECISION_LOSS;
    }

    if (auto const ter = checkOptionalBrokerCoverInflow(vault, sleBroker, roundedAmount);
        !isTesSuccess(ter))
        return ter;

    if (accountHolds(
            ctx.view,
            account,
            vaultAsset,
            FreezeHandling::ZeroIfFrozen,
            AuthHandling::ZeroIfUnauthorized,
            ctx.j,
            SpendableHandling::FullBalance) < roundedAmount)
        return tecINSUFFICIENT_FUNDS;

    return tesSUCCESS;
}

TER
LoanBrokerCoverDeposit::doApply()
{
    auto const& tx = ctx_.tx;

    auto const brokerID = tx[sfLoanBrokerID];
    auto broker = view().peek(keylet::loanBroker(brokerID));
    if (!broker)             // LCOV_EXCL_LINE
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const vault = view().read(keylet::vault(broker->at(sfVaultID)));
    if (!vault)              // LCOV_EXCL_LINE
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const vaultAsset = vault->at(sfAsset);
    auto const brokerPseudoID = broker->at(sfAccount);

    // Re-round here (matches preclaim) so the same cover-scale-quantized
    // value drives both the trustline transfer and the cover increment;
    // see the rationale comment in preclaim.
    bool const fix320Enabled = view().rules().enabled(fixCleanup3_2_0);
    auto amount = [&] -> STAmount {
        if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
        {
            // Cover deposit is an inflow to CoverAvailable, so it must floor
            // the sum, not just the delta.
            return creditToPosteriorBrokerCoverScale(
                vault, broker, tx[sfAmount], Number::RoundingMode::Downward);
        }
        if (!fix320Enabled)
            return tx[sfAmount];

        return roundToScale(
            tx[sfAmount],
            scale(broker->at(sfCoverAvailable), vaultAsset),
            Number::RoundingMode::Downward);
    }();

    // We validated zero-or-negative amount in preclaim, if we ended up with one now, fail hard.
    // LCOV_EXCL_START
    if (amount <= beast::kZero)
    {
        JLOG(j_.error()) << "LoanBrokerCoverDeposit: deposit amount: " << tx[sfAmount]
                         << " is zero or negative";
        return tecINTERNAL;
    }
    // LCOV_EXCL_STOP

    // On a line shared with collateral the deposit is what the line can take at its last digit,
    // and the cover rises by what the line gained.
    bool const sharedLine = loanCoverSharesCollateralLine(broker, vaultAsset);
    STAmount lineBefore{vaultAsset};
    if (sharedLine)
    {
        amount = loanCoverMoveAmount(view(), broker, amount, true);
        if (amount == beast::kZero)
        {
            JLOG(j_.warn()) << "LoanBrokerCoverDeposit: deposit amount: " << tx[sfAmount]
                            << " is below the last digit of the pseudo-account's line";
            return tecPRECISION_LOSS;
        }
        lineBefore = loanCollateralLine(view(), broker, vaultAsset);
    }

    // Transfer assets from depositor to pseudo-account.
    // Preclaim checked the depositor can send the amount, at least what is sent here.
    // LCOV_EXCL_START
    if (auto ter =
            accountSend(view(), accountID_, brokerPseudoID, amount, j_, {}, WaiveTransferFee::Yes))
        return ter;
    // LCOV_EXCL_STOP

    // Increase the LoanBroker's CoverAvailable by Amount
    Number credit = amount;
    if (sharedLine)
        credit = loanCoverLineGain(view(), broker, lineBefore, amount);
    loanAdjustCover(broker, vaultAsset, credit);
    view().update(broker);

    associateAsset(*broker, vaultAsset);

    return tesSUCCESS;
}

void
LoanBrokerCoverDeposit::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanBrokerCoverDeposit::finalizeInvariants(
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
