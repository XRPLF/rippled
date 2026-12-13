#include <xrpl/tx/transactors/vault/VaultDeposit.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/ledger/helpers/VaultManagerHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace xrpl {

// True if debiting `assets` would leave the depositor's balance where it started, so the deposit
// would mint shares against a transfer that never happened. Asking the balance directly whether it
// notices the debit avoids having to infer the rounding step: it has to be the stored balance that
// answers, because that magnitude is what governs the rounding, and it is not the same as the
// spendable amount, which also counts what the counterparty's limit allows.
[[nodiscard]]
static bool
roundsToZeroForDepositor(
    ReadView const& view,
    AccountID const& account,
    STAmount const& assets,
    beast::Journal j)
{
    if (assets.integral())
        return false;

    auto const balance = accountHolds(
        view,
        account,
        assets.asset(),
        FreezeHandling::ZeroIfFrozen,
        AuthHandling::ZeroIfUnauthorized,
        j,
        SpendableHandling::SimpleBalance);

    if (balance - assets != balance)
        return false;

    JLOG(j.warn()) << "VaultDeposit: amount " << assets.getFullText()
                   << " leaves the depositor's balance " << balance.getFullText() << " unchanged";
    return true;
}

bool
VaultDeposit::checkExtraFeatures(PreflightContext const& ctx)
{
    return !ctx.tx.isFieldPresent(sfShareMPTID) || ctx.rules.enabled(featureStructuredCredit);
}

NotTEC
VaultDeposit::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfVaultID] == beast::kZero)
    {
        JLOG(ctx.j.debug()) << "VaultDeposit: zero/empty vault ID.";
        return temMALFORMED;
    }

    if (ctx.tx[sfAmount] <= beast::kZero)
        return temBAD_AMOUNT;

    return tesSUCCESS;
}

TER
VaultDeposit::preclaim(PreclaimContext const& ctx)
{
    auto const fix320Enabled = ctx.view.rules().enabled(fixCleanup3_2_0);
    auto const fix330Enabled = ctx.view.rules().enabled(fixCleanup3_3_0);

    auto const vault = ctx.view.read(keylet::vault(ctx.tx[sfVaultID]));
    if (!vault)
        return tecNO_ENTRY;

    if (ctx.view.rules().enabled(featureLendingProtocolV1_1))
    {
        auto const phase = getVaultPhase(ctx.view, vault);
        if (phase == VaultPhase::Investment || phase == VaultPhase::Redemption)
        {
            JLOG(ctx.j.debug()) << "VaultDeposit: vault deposit is not allowed in the investment "
                                   "or redemption phase.";
            return tecEXPIRED;
        }
    }

    // A rolling vault deals only inside its window.
    if (ctx.view.rules().enabled(featureVaultContinuousAccrual) &&
        !inDealingWindow(ctx.view, vault))
    {
        JLOG(ctx.j.debug()) << "VaultDeposit: vault is outside its dealing window.";
        return tecTOO_SOON;
    }

    // Role-holders are paid in the unit of account and never deal in the vault.
    if (isVaultRoleHolder(ctx.view, vault->key(), ctx.tx[sfAccount]))
        return tecNO_PERMISSION;

    // A managed vault prices shares only from fresh marks and outside a halt.
    if (auto const ter = checkVaultMarks(ctx.view, vault); !isTesSuccess(ter))
        return ter;

    auto const& account = ctx.tx[sfAccount];
    auto const amount = ctx.tx[sfAmount];
    auto const vaultAsset = vault->at(sfAsset);
    if (amount.asset() != vaultAsset)
        return tecWRONG_ASSET;

    auto const& vaultAccount = vault->at(sfAccount);
    if (auto ter = canTransfer(ctx.view, vaultAsset, account, vaultAccount); !isTesSuccess(ter))
    {
        JLOG(ctx.j.debug()) << "VaultDeposit: vault assets are non-transferable.";
        return ter;
    }

    auto const vaultClass = vaultClassForTx(vault, ctx.tx);
    if (!vaultClass)
        return tecWRONG_ASSET;
    auto const mptIssuanceID = vaultClass->share;
    auto const vaultShare = MPTIssue(mptIssuanceID);
    if (vaultShare == amount.asset())
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.error()) << "VaultDeposit: vault shares and assets cannot be same.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.error()) << "VaultDeposit: missing issuance of vault shares.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (sleIssuance->isFlag(lsfMPTLocked))
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.error()) << "VaultDeposit: issuance of vault shares is locked.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // A debt class is funded only with equity beneath it.
    if (vaultClass->tranche)
    {
        auto const equity = ctx.view.read(keylet::mptokenIssuance(vault->at(sfShareMPTID)));
        if (!equity || equity->at(sfOutstandingAmount) == 0)
        {
            JLOG(ctx.j.debug()) << "VaultDeposit: no equity beneath the debt class.";
            return tecTRANCHE_COVERAGE;
        }
    }

    if (fix330Enabled)
    {
        if (auto const ret = checkDepositFreeze(ctx.view, account, vaultAccount, vaultAsset))
            return ret;
    }
    else
    {
        // Cannot deposit inside Vault an Asset frozen for the depositor
        if (isFrozen(ctx.view, account, vaultAsset))
            return vaultAsset.holds<Issue>() ? tecFROZEN : tecLOCKED;

        // Cannot deposit if the shares of the vault are frozen
        if (isFrozen(ctx.view, account, vaultShare))
            return tecLOCKED;
    }

    // The vault owner is authorized to deposit unconditionally. An expired
    // credential is tolerated here because doApply deletes it.
    if (vault->isFlag(lsfVaultPrivate) && account != vault->at(sfOwner))
    {
        if (auto const err = checkVaultDomain(ctx.view, sleIssuance, account, SuppressExpired::Yes);
            !isTesSuccess(err))
            return err;
    }

    // Source MPToken must exist (if asset is an MPT)
    if (auto const ter = requireAuth(ctx.view, vaultAsset, account); !isTesSuccess(ter))
        return ter;

    auto const roundedAmount = fix320Enabled
        ? roundToPosteriorVaultScale(vault, amount, Number::RoundingMode::TowardsZero)
        : amount;

    if (fix320Enabled && roundedAmount == beast::kZero)
    {
        JLOG(ctx.j.warn()) << "VaultDeposit: deposit amount: " << ctx.tx[sfAmount]
                           << " is zero at vault scale";
        return tecPRECISION_LOSS;
    }

    auto const accountBalance = accountHolds(
        ctx.view,
        account,
        vaultAsset,
        FreezeHandling::ZeroIfFrozen,
        AuthHandling::ZeroIfUnauthorized,
        ctx.j,
        SpendableHandling::FullBalance);

    if (accountBalance < roundedAmount)
        return tecINSUFFICIENT_FUNDS;

    // IOU precision checks
    if (fix320Enabled && !roundedAmount.integral())
    {
        // reject deposits that would canonicalize to a no-op at the depositor's trustline scale.
        // Skipped for issuer-as-depositor: accountHolds returns (kMaxValue @ kMaxOffset) which
        // would always trip the predicate.
        if (account != amount.getIssuer() &&
            amount.isZeroAtScale(scale(accountBalance, vaultAsset)))
        {
            JLOG(ctx.j.warn()) << "VaultDeposit: amount " << amount.getFullText()
                               << " rounds to zero at counterparty trust-line scale";
            return tecPRECISION_LOSS;
        }
    }

    return tesSUCCESS;
}

TER
VaultDeposit::doApply()
{
    bool const fix320Enabled = view().rules().enabled(fixCleanup3_2_0);
    bool const fix340Enabled = view().rules().enabled(fixCleanup3_4_0);
    auto const vault = view().peek(keylet::vault(ctx_.tx[sfVaultID]));
    auto const applyViewContext = ctx_.getApplyViewContext();
    if (!vault)
        return tefINTERNAL;  // LCOV_EXCL_LINE
    auto const vaultAsset = vault->at(sfAsset);

    // Post-amendment IOU only: round toward zero to the AssetsTotal precision so
    // a sub-ULP tail can't be silently absorbed by one rail and not the other.
    auto const amount = fix320Enabled
        ? roundToPosteriorVaultScale(vault, ctx_.tx[sfAmount], Number::RoundingMode::TowardsZero)
        : ctx_.tx[sfAmount];

    // We validated zero-amount in preclaim, if we ended up with zero now, fail hard.
    if (amount == beast::kZero)
    {
        // LCOV_EXCL_START
        JLOG(j_.error()) << "VaultDeposit: deposit amount: " << ctx_.tx[sfAmount] << " is zero";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Make sure the depositor can hold shares.
    auto const vaultClass = vaultClassForTx(vault, ctx_.tx);
    if (!vaultClass)
        return tefINTERNAL;  // LCOV_EXCL_LINE
    auto const mptIssuanceID = vaultClass->share;
    auto const sleIssuance = view().read(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
    {
        // LCOV_EXCL_START
        JLOG(j_.error()) << "VaultDeposit: missing issuance of vault shares.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Classes are priced by the waterfall over sfAssetsTotal, with coupons settled to now.
    auto const now = view().parentCloseTime();
    bool const hasTranches = vault->isFieldPresent(sfTranches);
    std::vector<Number> marginsBefore;
    if (hasTranches)
    {
        settleTranches(vault, now);
        marginsBefore = trancheMargins(vault, now);
    }
    // The gross includes the interest accrued since each loan last settled, as
    // the vault-level conversions do; a waived loss leaves netAssetsTotal alone.
    Number const grossTotal =
        assetsTotalForWithdrawal(view(), vault, WaiveUnrealizedLoss::Yes);
    Number const classTotal =
        hasTranches ? vaultClassValue(vault, *vaultClass, now, grossTotal) : grossTotal;
    if (hasTranches)
    {
        // New money must not buy into a class worth less than it is owed.
        bool const impaired = vaultClass->tranche
            ? classTotal < trancheClaim(
                               vault->getFieldArray(sfTranches)[*vaultClass->tranche],
                               vault->getFieldU32(sfTrancheAccrualTime),
                               now)
            : classTotal == beast::kZero && sleIssuance->at(sfOutstandingAmount) != 0;
        if (impaired)
        {
            JLOG(j_.debug()) << "VaultDeposit: the share class is impaired.";
            return tecTRANCHE_IMPAIRED;
        }
    }

    auto const& vaultAccount = vault->at(sfAccount);
    // Note, vault owner is always authorized
    if (vault->isFlag(lsfVaultPrivate) && accountID_ != vault->at(sfOwner))
    {
        if (auto const err = enforceMPTokenAuthorization(
                applyViewContext, mptIssuanceID, accountID_, preFeeBalance_, j_);
            !isTesSuccess(err))
            return err;
    }
    else  // !vault->isFlag(lsfVaultPrivate) || accountID_ == vault->at(sfOwner)
    {
        // No authorization needed, but must ensure there is MPToken
        if (!view().exists(keylet::mptoken(mptIssuanceID, accountID_)))
        {
            if (auto const err = authorizeMPToken(
                    applyViewContext, preFeeBalance_, mptIssuanceID, accountID_, ctx_.journal);
                !isTesSuccess(err))
                return err;
        }

        // If the vault is private, set the authorized flag for the vault owner
        if (vault->isFlag(lsfVaultPrivate))
        {
            // This follows from the reverse of the outer enclosing if condition
            XRPL_ASSERT(
                accountID_ == vault->at(sfOwner), "xrpl::VaultDeposit::doApply : account is owner");
            if (auto const err = authorizeMPToken(
                    applyViewContext,
                    preFeeBalance_,             // priorBalance
                    mptIssuanceID,              // mptIssuanceID
                    sleIssuance->at(sfIssuer),  // account
                    ctx_.journal,
                    {},         // flags
                    accountID_  // holderID
                );
                !isTesSuccess(err))
                return err;
        }
    }

    // The first deal of a window fixes the price every deal in that window
    // converts at, so a participant early in a long window cannot capture a loan
    // payment that lands later in it.
    // A struck price is a price of the vault's own share, so a vault with
    // tranches prices each class by the waterfall instead.
    if (!hasTranches)
        strikeWindowPrice(view(), vault, sleIssuance);

    // The deposit fee is taken from the assets in; shares are minted for the net
    // and the fee stays in the vault, lifting every existing holder. An empty
    // vault has no holders to lift, so the first deposit pays nothing. Rounded
    // up so the rounding never favours the depositor over the holders.
    STAmount depositFee{amount.asset()};
    if (view().rules().enabled(featureVaultContinuousAccrual))
    {
        std::uint32_t const feeRate = vault->at(sfDepositFee);
        if (feeRate != 0 && getAssetsTotal(vault) != beast::kZero)
        {
            depositFee = STAmount{
                amount.asset(),
                roundToAsset(
                    amount.asset(),
                    tenthBipsOfValue(Number{amount}, TenthBips32{feeRate}),
                    scale(amount, amount.asset()),
                    Number::RoundingMode::Upward)};
        }
    }
    STAmount const netAmount = amount - depositFee;
    if (netAmount <= beast::kZero)
        return tecPRECISION_LOSS;

    STAmount sharesCreated = {MPTIssue{mptIssuanceID}}, assetsDeposited;

    // Number arithmetic can throw overflow_error when Scale and totals are large. Caught below.
    try
    {
        // Compute exchange before transferring any amounts.
        {
            auto const maybeShares = hasTranches
                ? assetsToSharesDeposit(vault, sleIssuance, netAmount, classTotal)
                : assetsToSharesDeposit(view(), vault, sleIssuance, netAmount);
            if (!maybeShares)
                return tecINTERNAL;  // LCOV_EXCL_LINE
            sharesCreated = *maybeShares;
        }

        if (sharesCreated == beast::kZero)
            return tecPRECISION_LOSS;

        // Convert shares back to assets so the depositor is debited for the amount actually minted.
        // The truncated share count is worth <= amount; without this the difference would be
        // credited to the vault for free.
        auto const maybeAssets = hasTranches
            ? sharesToAssetsDeposit(vault, sleIssuance, sharesCreated, classTotal)
            : sharesToAssetsDeposit(view(), vault, sleIssuance, sharesCreated);
        if (!maybeAssets)
        {
            return tecINTERNAL;  // LCOV_EXCL_LINE
        }
        // The round-trip must never return more than the original amount. If it does, a conversion
        // helper is broken. Reject rather than overcharge the depositor.
        if (*maybeAssets > netAmount)
        {
            // LCOV_EXCL_START
            JLOG(j_.error()) << "VaultDeposit: would take more than offered.";
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }
        assetsDeposited = *maybeAssets + depositFee;

        // Post-fixCleanup3_4_0: round the deposit to the sfAssetsTotal scale so all accounting
        // fields (trust line / MPT, sfAssetsAvailable, sfAssetsTotal) change by the same
        // representable delta.
        if (fix340Enabled)
        {
            // Round down at the posterior sfAssetsTotal scale so the vault is credited by no more
            // than the depositor paid. Keep the share count from the first round trip: the clamp
            // only drops a last digit of the new total. Converting the clamped amount back to
            // shares would mint fewer shares while still charging the N-share debit.
            auto const maybeClamped = clampToAssetsTotalScale(vault, assetsDeposited);
            if (!maybeClamped)
                return maybeClamped.error();
            assetsDeposited = *maybeClamped;

            // The actual deposit amount is truncated to whole shares, converted back to assets,
            // and clamped to the sfAssetsTotal scale (post-fixCleanup3_4_0). Check the depositor's
            // balance here—after clamping—before making any state changes.
            if (roundsToZeroForDepositor(view(), accountID_, assetsDeposited, j_))
                return tecPRECISION_LOSS;
        }
    }
    catch (std::overflow_error const&)
    {
        // It's easy to hit this exception from Number with large enough Scale
        // so we avoid spamming the log and only use debug here.
        JLOG(j_.debug())  //
            << "VaultDeposit: overflow error with"
            << " scale=" << (int)vault->at(sfScale).value()  //
            << ", assetsTotal=" << vault->at(sfAssetsTotal).value()
            << ", sharesTotal=" << sleIssuance->at(sfOutstandingAmount) << ", amount=" << amount;
        return tecPATH_DRY;
    }

    if (auto const ter = checkOptionalVaultInflow(vault, assetsDeposited); !isTesSuccess(ter))
        return ter;

    XRPL_ASSERT(
        sharesCreated.asset() != assetsDeposited.asset(),
        "xrpl::VaultDeposit::doApply : assets are not shares");

    if (auto const ter = adjustVaultCash(vault, assetsDeposited, j_); !isTesSuccess(ter))
        return ter;  // LCOV_EXCL_LINE
    if (vaultClass->tranche)
        addTranchePrincipal(vault, *vaultClass->tranche, assetsDeposited);
    view().update(vault);

    // A deposit must not push the vault over its limit.
    auto const maximum = *vault->at(sfAssetsMaximum);
    if (maximum != 0 && getAssetsTotal(vault) > maximum)
        return tecLIMIT_EXCEEDED;

    if (hasTranches && trancheCoverageBreached(vault, marginsBefore, now))
    {
        JLOG(j_.debug()) << "VaultDeposit: the deposit would breach tranche coverage.";
        return tecTRANCHE_COVERAGE;
    }

    // Transfer assets from depositor to vault.
    if (auto const ter = accountSend(
            view(), accountID_, vaultAccount, assetsDeposited, j_, {}, WaiveTransferFee::Yes);
        !isTesSuccess(ter))
        return ter;

    // This check is wrong. Disable it with fixCleanup3_2_0.
    // For XRP and MPT the predicate is structurally unsatisfiable: xrpLiquid clamps at zero, and
    // MPT balances are unsigned. For IOUs it only fires when the deposit drove the depositor's
    // trust line into debt the exact case preclaim authorizes via SpendableHandling::FullBalance.
    // The check thus converts a preclaim- authorized deposit into tefINTERNAL after the asset
    // transfer.
    if (!fix320Enabled)
    {
        // Sanity check
        if (accountHolds(
                view(),
                accountID_,
                assetsDeposited.asset(),
                FreezeHandling::IgnoreFreeze,
                AuthHandling::IgnoreAuth,
                j_) < beast::kZero)
        {
            JLOG(j_.error()) << "VaultDeposit: negative balance of account assets.";
            return tefINTERNAL;
        }
    }

    // Transfer shares from vault to depositor.
    if (auto const ter = accountSend(
            view(), vaultAccount, accountID_, sharesCreated, j_, {}, WaiveTransferFee::Yes);
        !isTesSuccess(ter))
        return ter;

    // Start this holder's redemption period. Stamped on their own share MPToken
    // so each holder carries their own clock, and pushed out by a later deposit
    // rather than kept from the first one.
    if (view().rules().enabled(featureVaultContinuousAccrual))
    {
        if (std::uint32_t const period = vault->at(sfRedemptionPeriod); period != 0)
        {
            if (auto const sleMpt = view().peek(keylet::mptoken(mptIssuanceID, accountID_)))
            {
                // Saturates at the last NetClock time, so a period past it keeps
                // the fee rather than wrapping to a time already passed.
                std::uint64_t const after =
                    std::uint64_t{view().header().parentCloseTime.time_since_epoch().count()} +
                    period;
                sleMpt->at(sfRedemptionAfter) = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(after, std::numeric_limits<std::uint32_t>::max()));
                view().update(sleMpt);
            }
        }
    }

    associateAsset(*vault, vaultAsset);

    return tesSUCCESS;
}

void
VaultDeposit::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
VaultDeposit::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
