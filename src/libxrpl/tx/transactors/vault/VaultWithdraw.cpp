#include <xrpl/tx/transactors/vault/VaultWithdraw.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>  // IWYU pragma: keep
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <stdexcept>

namespace xrpl {

bool
VaultWithdraw::checkExtraFeatures(PreflightContext const& ctx)
{
    return !ctx.tx.isFieldPresent(sfCredentialIDs) ||
        (ctx.rules.enabled(featureCredentials) && ctx.rules.enabled(fixCleanup3_4_0));
}

static WaiveUnrealizedLoss
shouldWaiveWithdrawal(ReadView const& view, AccountID const& account, SLE::ConstRef issuance)
{
    XRPL_ASSERT(
        issuance && issuance->getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::shouldWaiveWithdrawal : valid issuance sle");

    return view.rules().enabled(fixCleanup3_2_0) && isSoleShareholder(view, account, issuance)
        ? WaiveUnrealizedLoss::Yes
        : WaiveUnrealizedLoss::No;
}

static Rate
withdrawalTransferRate(
    ReadView const& view,
    AccountID const& account,
    AccountID const& destination,
    Asset const& asset)
{
    // Pre-fixCleanup3_5_0: every vault withdrawal waives the transfer fee.
    // Post-fixCleanup3_5_0: the fee applies only when a holder other than the issuer withdraws to
    // another such holder. fixLendingProtocolV1_2 refuses that withdrawal in preclaim, so with it
    // no withdrawal pays the fee.
    if (!view.rules().enabled(fixCleanup3_5_0))
        return kParityRate;

    if (asset.native() || destination == account || account == asset.getIssuer() ||
        destination == asset.getIssuer())
        return kParityRate;

    return transferRate(view, asset);
}

NotTEC
VaultWithdraw::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfVaultID] == beast::kZero)
    {
        JLOG(ctx.j.debug()) << "VaultWithdraw: zero/empty vault ID.";
        return temMALFORMED;
    }

    if (ctx.tx[sfAmount] <= beast::kZero)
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
VaultWithdraw::preclaim(PreclaimContext const& ctx)
{
    auto const fix313Enabled = ctx.view.rules().enabled(fixCleanup3_1_3);
    auto const fix320Enabled = ctx.view.rules().enabled(fixCleanup3_2_0);
    auto const fix330Enabled = ctx.view.rules().enabled(fixCleanup3_3_0);
    auto const fix340Enabled = ctx.view.rules().enabled(fixCleanup3_4_0);
    auto const lendingFixEnabled = ctx.view.rules().enabled(fixLendingProtocolV1_2);

    auto const vault = ctx.view.read(keylet::vault(ctx.tx[sfVaultID]));
    if (!vault)
        return tecNO_ENTRY;

    if (ctx.view.rules().enabled(featureLendingProtocolV1_1))
    {
        if (getVaultPhase(ctx.view, vault) == VaultPhase::Investment)
        {
            JLOG(ctx.j.debug())
                << "VaultWithdraw: vault withdrawal is not allowed in the investment phase.";
            return tecTOO_SOON;
        }
    }

    auto const amount = ctx.tx[sfAmount];
    auto const vaultAsset = vault->at(sfAsset);
    auto const vaultShare = vault->at(sfShareMPTID);
    if (amount.asset() != vaultAsset && amount.asset() != vaultShare)
        return tecWRONG_ASSET;

    auto const& vaultAccount = vault->at(sfAccount);
    auto const& account = ctx.tx[sfAccount];
    auto const& dstAcct = ctx.tx[~sfDestination].value_or(account);

    // Post-fixLendingProtocolV1_2: assets can be paid out only to the submitter
    // or returned to the asset's issuer. XRP has no issuer account, so an XRP
    // vault pays out only to the submitter. Checked before credentials,
    // authorization, freeze and domain, so the result does not depend on them.
    if (lendingFixEnabled && dstAcct != account && dstAcct != vaultAsset.getIssuer())
    {
        JLOG(ctx.j.debug()) << "VaultWithdraw: third-party destination is not allowed.";
        return tecNO_PERMISSION;
    }

    // Post-fixCleanup3_2_0: withdraw is a recovery path that bypasses the
    // lsfMPTCanTransfer flag check, so an issuer cannot trap depositor funds.
    // Other transferability checks (IOU NoRipple, freeze, requireAuth) still
    // apply.
    auto const waive = fix320Enabled ? WaiveMPTCanTransfer::Yes : WaiveMPTCanTransfer::No;
    if (auto ter = canTransfer(ctx.view, vaultAsset, vaultAccount, dstAcct, waive);
        !isTesSuccess(ter))
    {
        JLOG(ctx.j.debug()) << "VaultWithdraw: vault assets are non-transferable.";
        return ter;
    }

    // Enforce valid withdrawal policy
    if (vault->at(sfWithdrawalPolicy) != kVaultStrategyFirstComeFirstServe)
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.error()) << "VaultWithdraw: invalid withdrawal policy.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Validate credentials (if any) before canWithdraw, since canWithdraw may
    // call credentials::authorizedDepositPreauth which assumes credentials
    // already exist.
    if (auto const err = credentials::valid(ctx.tx, ctx.view, account, ctx.j); !isTesSuccess(err))
        return err;

    // A pseudo-account belongs to a ledger object rather than to a person and
    // must never receive funds from a user-initiated transaction. Deposit
    // authorization, which every pseudo-account carries, already refuses the
    // payout, but it reports only that the destination declines deposits and
    // leaves the real reason unsaid.
    if (fix340Enabled && isPseudoAccount(ctx.view, dstAcct))
    {
        JLOG(ctx.j.debug()) << "VaultWithdraw: cannot withdraw into a pseudo-account.";
        return tecPSEUDO_ACCOUNT;
    }

    if (fix313Enabled && amount.asset() == vaultShare)
    {
        // Post-fixCleanup3_1_3: if the user specified shares, convert
        // to the equivalent asset amount before checking withdrawal
        // limits. Pre-amendment the limit check was skipped for
        // share-denominated withdrawals.
        auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(vaultShare));
        if (!sleIssuance)
        {
            // LCOV_EXCL_START
            JLOG(ctx.j.error()) << "VaultWithdraw: missing issuance of vault shares.";
            return tefINTERNAL;
            // LCOV_EXCL_STOP
        }

        // When the user is the sole shareholder they own both the available and future value.
        // We waive the unrealized-loss subtraction in this case to avoid user withdrawing all of
        // their shares but keeping future value in the vault.
        auto const waiveUnrealizedLoss = shouldWaiveWithdrawal(ctx.view, account, sleIssuance);
        try
        {
            auto const maybeAssets = sharesToAssetsWithdraw(
                vault, sleIssuance, amount, ctx.view.rules(), waiveUnrealizedLoss);
            if (!maybeAssets)
                return tefINTERNAL;  // LCOV_EXCL_LINE

            auto const rate = withdrawalTransferRate(ctx.view, account, dstAcct, vaultAsset);
            auto const amountToReceive = subtractTransferFee(*maybeAssets, rate);
            if (auto const ret = canWithdraw(
                    ctx.view,
                    account,
                    dstAcct,
                    amountToReceive,
                    ctx.tx.isFieldPresent(sfDestinationTag),
                    ctx.tx[~sfCredentialIDs]))
                return ret;
        }
        catch (std::overflow_error const&)
        {
            // It's easy to hit this exception from Number with large enough Scale
            // so we avoid spamming the log and only use debug here.
            JLOG(ctx.j.debug())  //
                << "VaultWithdraw: overflow error with"
                << " scale=" << (int)vault->at(sfScale)  //
                << ", assetsTotal=" << vault->at(sfAssetsTotal)
                << ", sharesTotal=" << sleIssuance->at(sfOutstandingAmount)
                << ", amount=" << amount.value();
            return tecPATH_DRY;
        }
    }
    else
    {
        if (auto const ret = canWithdraw(ctx.view, ctx.tx))
            return ret;
    }

    // If sending to Account (i.e. not a transfer), we will also create (only
    // if authorized) a trust line or MPToken as needed, in doApply().
    // Destination MPToken or trust line must exist if _not_ sending to Account.
    AuthType const authType = account == dstAcct ? AuthType::WeakAuth : AuthType::StrongAuth;
    if (auto const ter = requireAuth(ctx.view, vaultAsset, dstAcct, authType); !isTesSuccess(ter))
        return ter;

    // A payout to another account transfers the submitter's asset, so the
    // submitter must be authorized to hold it, as a Payment checks its sender.
    // Legacy refuses an unauthorized MPToken and a missing one. A payout to the
    // issuer only returns the asset, so it is not checked.
    if (lendingFixEnabled && account != dstAcct && dstAcct != vaultAsset.getIssuer())
    {
        if (auto const ter = requireAuth(ctx.view, vaultAsset, account, AuthType::Legacy);
            !isTesSuccess(ter))
            return ter;
    }

    // Fail early when self-destination would have to create a holding.
    // Skip when a holding already exists: canAddHolding does not look at that,
    // and would block a no-op create (the DefaultRipple-cleared self-withdraw).
    if (fix340Enabled && account == dstAcct && !holdingExists(ctx.view, dstAcct, vaultAsset))
    {
        if (auto const ter = canAddHolding(ctx.view, vaultAsset); !isTesSuccess(ter))
            return ter;
    }

    // The checks above only establish that an account may hold the asset. A
    // private vault additionally restricts who may take part in it, so paying
    // its asset out to a third party requires both ends of that payout to be
    // inside the vault's permissioned domain. VaultDeposit applies the same
    // domain check on the way in.
    //
    // Two cases deliberately skip the check. Withdrawing to self is never
    // restricted: losing vault access must not strand funds already deposited.
    // The asset issuer is always allowed to receive, which keeps the return
    // path for frozen assets open even for a submitter who lost access.
    // fixLendingProtocolV1_2 refuses every other destination earlier, so with
    // it this check is never reached.
    if (fix340Enabled && vault->isFlag(lsfVaultPrivate) && dstAcct != account &&
        dstAcct != vaultAsset.getIssuer())
    {
        auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(vaultShare));
        if (!sleIssuance)
        {
            // LCOV_EXCL_START
            JLOG(ctx.j.error()) << "VaultWithdraw: missing issuance of vault shares.";
            return tefINTERNAL;
            // LCOV_EXCL_STOP
        }

        // Unlike VaultDeposit we do not suppress tecEXPIRED: there is no
        // doApply step here that would clean up the expired credential.
        if (auto const ter = checkVaultDomain(ctx.view, sleIssuance, account, SuppressExpired::No);
            !isTesSuccess(ter))
            return ter;

        if (auto const ter = checkVaultDomain(ctx.view, sleIssuance, dstAcct, SuppressExpired::No);
            !isTesSuccess(ter))
            return ter;
    }

    if (fix330Enabled)
    {
        // checkWithdrawFreeze checks the underlying asset on the source
        // (vault pseudo-account), the submitter, and the destination.
        // A separate share-level freeze check is unnecessary: vault shares
        // are issued by the vault pseudo-account, which cannot submit
        // MPTokenIssuanceSet to individually lock a holder's MPToken.
        // The only way shares become locked is transitively via the
        // underlying asset, which checkWithdrawFreeze covers.
        if (auto const ret =
                checkWithdrawFreeze(ctx.view, vaultAccount, account, dstAcct, vaultAsset))
            return ret;
    }
    else
    {
        // Cannot withdraw from a Vault an Asset frozen for the destination account
        if (auto const ret = checkFrozen(ctx.view, dstAcct, vaultAsset))
            return ret;

        // Cannot return shares to the vault, if the underlying asset was frozen for
        // the submitter
        if (auto const ret = checkFrozen(ctx.view, account, Asset{vaultShare}))
            return ret;
    }
    return tesSUCCESS;
}

TER
VaultWithdraw::doApply()
{
    bool const fix340Enabled = view().rules().enabled(fixCleanup3_4_0);
    auto const vault = view().peek(keylet::vault(ctx_.tx[sfVaultID]));
    auto const applyViewContext = ctx_.getApplyViewContext();
    if (!vault)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    auto const mptIssuanceID = *(*vault)[sfShareMPTID];
    auto const sleIssuance = view().read(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
    {
        // LCOV_EXCL_START
        JLOG(j_.error()) << "VaultWithdraw: missing issuance of vault shares.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Note, we intentionally do not check lsfVaultPrivate flag on the Vault. If
    // you have a share in the vault, it means you were at some point authorized
    // to deposit into it, and this means you are also indefinitely authorized
    // to withdraw it to yourself. Sending the proceeds to somebody else is a
    // different matter: preclaim refuses it under fixLendingProtocolV1_2 and,
    // without that fix, checks it against the vault's permissioned domain.

    auto const amount = ctx_.tx[sfAmount];
    Asset const vaultAsset = vault->at(sfAsset);
    auto const dstAcct = ctx_.tx[~sfDestination].value_or(accountID_);
    auto const rate = withdrawalTransferRate(view(), accountID_, dstAcct, vaultAsset);

    MPTIssue const share{mptIssuanceID};
    STAmount sharesRedeemed = {share};
    STAmount assetsWithdrawn;

    // When the user is the sole shareholder they own both the available and future value.
    // We waive the unrealized-loss subtraction in this case to avoid user withdrawing all of their
    // shares but keeping future value in the vault.
    auto const waiveUnrealizedLoss = shouldWaiveWithdrawal(view(), accountID_, sleIssuance);
    // Number arithmetic can throw overflow_error when Scale and totals are large. Caught below.
    try
    {
        if (amount.asset() == vaultAsset)
        {
            // Fixed assets, variable shares.
            //
            // Pre-fixCleanup3_4_0: shares were rounded to nearest, so the
            // round-trip back to assets could exceed the requested amount.
            // That over-delivers to the depositor and can bypass the
            // preclaim canWithdraw check on the destination, which was
            // validated against the requested amount only.
            // Post-amendment: truncate shares so assetsWithdrawn <=
            // requested amount by construction. If truncation yields zero
            // shares, the tecPRECISION_LOSS guard below fires.
            auto const truncate =
                view().rules().enabled(fixCleanup3_4_0) ? TruncateShares::Yes : TruncateShares::No;
            {
                auto const maybeShares = assetsToSharesWithdraw(
                    vault,
                    sleIssuance,
                    addTransferFee(amount, rate),
                    view().rules(),
                    truncate,
                    waiveUnrealizedLoss);
                if (!maybeShares)
                    return tecINTERNAL;  // LCOV_EXCL_LINE
                sharesRedeemed = *maybeShares;
            }

            // Shares are MPT (integer). Small requested amounts truncate to zero; refuse rather
            // than burn nothing while paying out assets.
            if (sharesRedeemed == beast::kZero)
                return tecPRECISION_LOSS;
            // Convert shares back to assets so the payout matches the shares actually burned, not
            // the requested amount. The extra would otherwise be paid from the vault for free.
            auto const maybeAssets = sharesToAssetsWithdraw(
                vault, sleIssuance, sharesRedeemed, view().rules(), waiveUnrealizedLoss);
            if (!maybeAssets)
                return tecINTERNAL;  // LCOV_EXCL_LINE
            assetsWithdrawn = *maybeAssets;
        }
        else if (amount.asset() == share)
        {
            // Fixed shares, variable assets. No round-trip: the share count is exactly what the
            // caller specified; only the payout amount is derived.
            sharesRedeemed = amount;
            auto const maybeAssets = sharesToAssetsWithdraw(
                vault, sleIssuance, sharesRedeemed, view().rules(), waiveUnrealizedLoss);
            if (!maybeAssets)
                return tecINTERNAL;  // LCOV_EXCL_LINE
            assetsWithdrawn = *maybeAssets;
        }
        else
        {
            return tefINTERNAL;  // LCOV_EXCL_LINE
        }
    }
    catch (std::overflow_error const&)
    {
        // It's easy to hit this exception from Number with large enough Scale
        // so we avoid spamming the log and only use debug here.
        JLOG(j_.debug())  //
            << "VaultWithdraw: overflow error with"
            << " scale=" << (int)vault->at(sfScale).value()  //
            << ", assetsTotal=" << vault->at(sfAssetsTotal).value()
            << ", sharesTotal=" << sleIssuance->at(sfOutstandingAmount)
            << ", amount=" << amount.value();
        // Overflow means this transaction cannot apply, but ledger state is still consistent.
        // Return tecPATH_DRY rather than a hard internal error.
        return tecPATH_DRY;
    }

    // The "final withdrawal" rule below handles its own zero-value case using
    // sfAssetsAvailable directly, so it is exempt from the checks below.
    bool const isFinalWithdrawal =
        sharesRedeemed == STAmount{share, sleIssuance->at(sfOutstandingAmount)};

    // FixedPrecision: a final withdrawal must not leave AssetsDeployed behind
    // with no shares to back it. A final withdrawal pays out AssetsAvailable
    // + AssetsDeployed, rounded to 16 digits; on a coarsened vault, an
    // AssetsDeployed below half a unit of AssetsAvailable's grid rounds
    // away, so the payout equals AssetsAvailable exactly and the vault would
    // be left with no shares and no cash but a non-zero AssetsDeployed.
    if (isFinalWithdrawal && getVaultVersion(vault) == VaultVersion::FixedPrecision &&
        Number(vault->at(sfAssetsDeployed)) != beast::kZero)
    {
        JLOG(j_.debug()) << "VaultWithdraw: cannot empty vault while AssetsDeployed is non-zero";
        return tecHAS_OBLIGATIONS;
    }

    // A non-final zero payout burns shares without a debit, failing ValidVault; refuse it unless it
    // is a dust exit. fixCleanup3_4_0 refuses it on the fixed-shares branch only (the fixed-assets
    // payout rounds to nearest), and only while value is left after the unrealized loss. Under
    // fixLendingProtocolV1_2 both conversions round down, so both branches can hit it, and it is
    // refused whenever the vault holds anything, as VaultClawback does: shares that an impairment
    // prices at zero still claim the vault's loans if they recover.
    bool const lendingFixEnabled = view().rules().enabled(fixLendingProtocolV1_2);
    bool const zeroPayout = [&] {
        if (isFinalWithdrawal || assetsWithdrawn != beast::kZero)
            return false;
        if (lendingFixEnabled)
            return getAssetsTotal(vault) != beast::kZero;
        return fix340Enabled && amount.asset() == share &&
            assetsTotalForWithdrawal(vault, waiveUnrealizedLoss) != beast::kZero;
    }();

    // Dust exit (see isDustExit): lets holders of worthless balances empty the vault. Only for a
    // whole-balance share redemption to self.
    bool const dustExit = zeroPayout && amount.asset() == share && dstAcct == accountID_ &&
        isDustExit(view(), vault, sleIssuance, accountID_, sharesRedeemed, j_);

    if (zeroPayout && !dustExit)
    {
        JLOG(j_.debug()) << "VaultWithdraw: withdrawal rounds to zero assets";
        return tecPRECISION_LOSS;
    }

    auto const assetsAvailable = vault->at(sfAssetsAvailable);
    if (fix340Enabled && !isFinalWithdrawal)
    {
        // A non-zero payout can be too small to change the stored balance at
        // STAmount's precision. Shares would still be burned, reject it instead.
        if (auto const ter = checkDebitNotDust(vault, assetsWithdrawn, j_, "VaultWithdraw");
            !isTesSuccess(ter))
            return ter;
    }

    // Post-fixCleanup3_3_0: preclaim already validated all freeze conditions
    // (checkWithdrawFreeze), so IgnoreFreeze avoids a redundant check that
    // would incorrectly return zero for vault pseudo-accounts whose shares
    // are frozen via a transitively frozen underlying asset.
    auto const freezeHandling = view().rules().enabled(fixCleanup3_3_0)
        ? FreezeHandling::IgnoreFreeze
        : FreezeHandling::ZeroIfFrozen;
    if (accountHolds(view(), accountID_, share, freezeHandling, AuthHandling::IgnoreAuth, j_) <
        sharesRedeemed)
    {
        JLOG(j_.debug()) << "VaultWithdraw: account doesn't hold enough shares";
        return tecINSUFFICIENT_FUNDS;
    }

    // Post-fixCleanup3_4_0: round the payout to the sfAssetsTotal scale so all three rails
    // (trust line / MPT, sfAssetsAvailable, sfAssetsTotal) change by the same representable delta.
    // Skip when assetsWithdrawn is already zero: the zero-payout guard above deliberately permits
    // a dust exit and a zero-asset withdrawal when nothing backs the shares (an empty vault, or
    // pre-fixLendingProtocolV1_2 a fully impaired one), and clamping-then-rejecting would undo
    // that. Also skip on the final-withdrawal path, which overwrites assetsWithdrawn with
    // sfAssetsAvailable below.
    if (fix340Enabled && !isFinalWithdrawal && assetsWithdrawn > beast::kZero)
    {
        // Check availability against the unclamped amount first, so a withdrawal that is both
        // over the vault's available balance and sub-ULP at the posterior sfAssetsTotal scale
        // reports tecINSUFFICIENT_FUNDS rather than tecPRECISION_LOSS. The clamp below only ever
        // shrinks assetsWithdrawn, so this check stays valid; the post-clamp check further down
        // remains in place to catch the (now smaller) clamped value too.
        if (*assetsAvailable < assetsWithdrawn)
        {
            JLOG(j_.debug()) << "VaultWithdraw: vault doesn't hold enough assets";
            return tecINSUFFICIENT_FUNDS;
        }

        // Number arithmetic can throw overflow_error when Scale and totals are large.
        try
        {
            // Round down at the posterior scale of the balance the payout actually
            // leaves -- AssetsAvailable on FixedPrecision, the AssetsTotal cache on
            // Legacy/CashBasis -- so the payout never exceeds the value represented
            // by the redeemed shares. sharesRedeemed is intentionally not
            // re-derived: any trimmed residue stays with remaining shareholders.
            auto const maybeClamped = clampVaultOutflow(vault, -assetsWithdrawn);
            if (!maybeClamped)
                return maybeClamped.error();  // LCOV_EXCL_LINE
            assetsWithdrawn = *maybeClamped;
        }
        // LCOV_EXCL_START
        catch (std::overflow_error const&)
        {
            // It's easy to hit this exception from Number with large enough Scale
            // so we avoid spamming the log and only use debug here.
            JLOG(j_.debug())  //
                << "VaultWithdraw: overflow error with"
                << " scale=" << (int)vault->at(sfScale).value()  //
                << ", assetsTotal=" << vault->at(sfAssetsTotal).value()
                << ", sharesTotal=" << sleIssuance->at(sfOutstandingAmount)
                << ", amount=" << amount.value();
            // Overflow means this transaction cannot apply, but ledger state is still consistent.
            // Return tecPATH_DRY rather than a hard internal error.
            return tecPATH_DRY;
        }
        // LCOV_EXCL_STOP
    }

    // The vault must have enough assets on hand.
    if (*assetsAvailable < assetsWithdrawn)
    {
        JLOG(j_.debug()) << "VaultWithdraw: vault doesn't hold enough assets";
        return tecINSUFFICIENT_FUNDS;
    }

    // Post-fixCleanup3_2_0: burning every outstanding share is only allowed when the vault has no
    // unrealized loss. Otherwise the resulting (shares == 0, assetsTotal > 0) state would violate
    // the zero-sized-vault invariant.
    //
    // The payout is set to the remaining AssetsAvailable. The helper result should already
    // equal that value in a clean vault; any mismatch is a rounding artifact and is logged.
    bool const finalPayout = view().rules().enabled(fixCleanup3_2_0) && isFinalWithdrawal;
    if (finalPayout)
    {
        // Unreachable: a final withdrawal with lossUnrealized > 0 has
        // assetsWithdrawn == assetsTotal > assetsAvailable, which the
        // insufficient-funds guard above already rejected.
        if (*vault->at(sfLossUnrealized) != beast::kZero)
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::VaultWithdraw::doApply : final withdrawal with non-zero unrealized loss");
            JLOG(j_.fatal())
                << "VaultWithdraw: "  //
                   "Cannot burn all outstanding shares while unrealized loss is non-zero";
            return tefINTERNAL;
            // LCOV_EXCL_STOP
        }

        STAmount const allAvailable{vaultAsset, *assetsAvailable};
        if (assetsWithdrawn != allAvailable)
        {
            JLOG(j_.error())  //
                << "VaultWithdraw: final withdrawal share-value mismatch;"
                << " computed=" << assetsWithdrawn.getText()
                << " assetsAvailable=" << allAvailable.getText();
        }
        assetsWithdrawn = allAvailable;
    }

    auto const assetsDelivered = subtractTransferFee(assetsWithdrawn, rate);
    if (assetsWithdrawn > beast::kZero && assetsDelivered == beast::kZero)
    {
        JLOG(j_.debug()) << "VaultWithdraw: transfer fee reduces the payout to zero";
        return tecPRECISION_LOSS;
    }

    if (finalPayout && getVaultVersion(vault) != VaultVersion::FixedPrecision)
    {
        // Do not let dust accumulate in the Vault.
        vault->at(sfAssetsTotal) = 0;
        vault->at(sfAssetsAvailable) = 0;
    }
    else if (auto const ter = adjustVaultCash(vault, -assetsWithdrawn, j_); !isTesSuccess(ter))
    {
        return ter;  // LCOV_EXCL_LINE
    }
    view().update(vault);

    auto const& vaultAccount = vault->at(sfAccount);

    // Transfer shares from depositor to vault.
    if (auto const ter = accountSend(
            view(), accountID_, vaultAccount, sharesRedeemed, j_, {}, WaiveTransferFee::Yes);
        !isTesSuccess(ter))
        return ter;

    // Try to remove MPToken for shares, if the account balance is zero. Vault
    // pseudo-account will never set lsfMPTAuthorized, so we ignore flags.
    // Keep MPToken if holder is the vault owner.
    if (accountID_ != vault->at(sfOwner))
    {
        if (auto const ter =
                removeEmptyHolding(applyViewContext, accountID_, sharesRedeemed.asset(), j_);
            isTesSuccess(ter))
        {
            JLOG(j_.debug())  //
                << "VaultWithdraw: removed empty MPToken for vault shares"
                << " MPTID=" << to_string(mptIssuanceID)  //
                << " account=" << toBase58(accountID_);
        }
        else if (ter != tecHAS_OBLIGATIONS)
        {
            // LCOV_EXCL_START
            JLOG(j_.error())  //
                << "VaultWithdraw: failed to remove MPToken for vault shares"
                << " MPTID=" << to_string(mptIssuanceID)  //
                << " account=" << toBase58(accountID_)    //
                << " with result: " << transToken(ter);
            return ter;
            // LCOV_EXCL_STOP
        }
        // else quietly ignore, account balance is not zero
    }

    associateAsset(*vault, vaultAsset);

    // A dust exit pays nothing: do not send a zero amount or create a holding for it.
    if (dustExit)
        return tesSUCCESS;

    return doWithdraw(
        applyViewContext,
        accountID_,
        dstAcct,
        vaultAccount,
        preFeeBalance_,
        assetsDelivered,
        assetsWithdrawn,
        j_);
}

void
VaultWithdraw::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
VaultWithdraw::finalizeInvariants(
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
