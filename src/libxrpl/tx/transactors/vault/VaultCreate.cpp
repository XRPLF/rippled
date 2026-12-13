#include <xrpl/tx/transactors/vault/VaultCreate.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/MPTokenHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/transactors/token/MPTokenIssuanceCreate.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace xrpl {

bool
VaultCreate::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!ctx.rules.enabled(featureMPTokensV1))
        return false;

    if (ctx.tx.isFieldPresent(sfDomainID) && !ctx.rules.enabled(featurePermissionedDomains))
        return false;

    if (!ctx.rules.enabled(featureLendingProtocolV1_1) &&
        (ctx.tx.isFieldPresent(sfVaultKind) || ctx.tx.isFieldPresent(sfSubscriptionDate) ||
         ctx.tx.isFieldPresent(sfRedemptionDate)))
        return false;

    if (!ctx.rules.enabled(featureVaultContinuousAccrual) &&
        (ctx.tx.isFieldPresent(sfDealingInterval) || ctx.tx.isFieldPresent(sfDealingWindow) ||
         ctx.tx.isFieldPresent(sfDepositFee) || ctx.tx.isFieldPresent(sfRedemptionFee) ||
         ctx.tx.isFieldPresent(sfRedemptionPeriod) || ctx.tx.isFieldPresent(sfAccountingMethod)))
        return false;

    if (ctx.tx.isFieldPresent(sfTranches) && !ctx.rules.enabled(featureStructuredCredit))
        return false;

    return true;
}

std::uint32_t
VaultCreate::getFlagsMask(PreflightContext const& ctx)
{
    return tfVaultCreateMask;
}

NotTEC
VaultCreate::preflight(PreflightContext const& ctx)
{
    if (!validDataLength(ctx.tx[~sfData], kMaxDataPayloadLength))
        return temMALFORMED;

    if (auto const withdrawalPolicy = ctx.tx[~sfWithdrawalPolicy])
    {
        // Enforce valid withdrawal policy
        if (*withdrawalPolicy != kVaultStrategyFirstComeFirstServe)
            return temMALFORMED;
    }

    if (auto const domain = ctx.tx[~sfDomainID])
    {
        if (*domain == beast::kZero)
        {
            return temMALFORMED;
        }
        if (!ctx.tx.isFlag(tfVaultPrivate))
        {
            return temMALFORMED;  // DomainID only allowed on private vaults
        }
    }

    if (auto const assetMax = ctx.tx[~sfAssetsMaximum])
    {
        if (*assetMax < beast::kZero)
            return temMALFORMED;

        // An AssetsMaximum out of range for the asset, e.g. XRP above
        // STAmount::kMaxNativeN, would throw when rounded to the asset.
        if (ctx.rules.enabled(fixCleanup3_5_0) && !isRepresentable(ctx.tx[sfAsset], *assetMax))
            return temMALFORMED;
    }

    if (auto const metadata = ctx.tx[~sfMPTokenMetadata])
    {
        if (metadata->empty() || metadata->length() > kMaxMpTokenMetadataLength)
            return temMALFORMED;
    }

    if (auto const scale = ctx.tx[~sfScale])
    {
        auto const vaultAsset = ctx.tx[sfAsset];
        if (vaultAsset.holds<MPTIssue>() || vaultAsset.native())
            return temMALFORMED;

        auto const maximumScale = getVaultDefaultVersion(ctx.rules) == VaultVersion::FixedPrecision
            ? kFixedPrecisionVaultMaximumIouScale
            : kLegacyVaultMaximumIouScale;
        if (scale > maximumScale)
            return temMALFORMED;
    }

    if (!isValidVaultKind(ctx.tx))
        return temMALFORMED;
    auto const kind = getVaultKind(ctx.tx);
    auto const hasSubscription = ctx.tx.isFieldPresent(sfSubscriptionDate);
    auto const hasRedemption = ctx.tx.isFieldPresent(sfRedemptionDate);
    auto const isClosedEnded = kind == VaultKind::ClosedEnded;
    auto const isRolling = kind == VaultKind::Rolling;
    if (!isClosedEnded && !isRolling && (hasSubscription || hasRedemption))
        return temMALFORMED;
    if (isClosedEnded)
    {
        if (!hasSubscription || !hasRedemption)
            return temMALFORMED;
        if (!isValidClosedEndedGap(ctx.tx[sfSubscriptionDate], ctx.tx[sfRedemptionDate]))
            return temMALFORMED;
    }

    auto const hasInterval = ctx.tx.isFieldPresent(sfDealingInterval);
    auto const hasWindow = ctx.tx.isFieldPresent(sfDealingWindow);
    if (!isRolling && (hasInterval || hasWindow))
        return temMALFORMED;
    if (isRolling)
    {
        // A rolling vault deals in a window that reopens every DealingInterval;
        // SubscriptionDate is when the first one opens. RedemptionDate belongs
        // to the closed-ended structure and has no meaning here.
        if (!hasSubscription || hasRedemption || !hasInterval || !hasWindow)
            return temMALFORMED;
        if (ctx.tx[sfDealingWindow] == 0 || ctx.tx[sfDealingWindow] >= ctx.tx[sfDealingInterval])
            return temMALFORMED;
    }

    // Legacy is never assigned to a new vault: it recognizes a loan's whole-life
    // interest at origination, which is the defect this amendment closes.
    if (auto const method = ctx.tx[~sfAccountingMethod];
        method && (*method == kVaultAccountingLegacy || *method > kVaultAccountingAccrual))
        return temMALFORMED;

    if (ctx.tx[~sfAccountingMethod] == kVaultAccountingAccrual && !isAccrualAvailable(ctx.rules))
        return temMALFORMED;

    // A redemption period without a fee to gate would never be read.
    if (ctx.tx.isFieldPresent(sfRedemptionPeriod) && !ctx.tx.isFieldPresent(sfRedemptionFee))
        return temMALFORMED;

    if (ctx.tx[~sfDepositFee].value_or(0) > kMaxVaultFee ||
        ctx.tx[~sfRedemptionFee].value_or(0) > kMaxVaultFee)
        return temMALFORMED;

    if (ctx.tx.isFieldPresent(sfTranches))
    {
        auto const& tranches = ctx.tx.getFieldArray(sfTranches);
        if (tranches.empty() || tranches.size() > kMaxVaultTranches)
            return temMALFORMED;
        for (auto const& tranche : tranches)
        {
            // The ledger assigns the issuance and the balances; the transaction only declares
            // the coupon, the subordination and the metadata.
            if (tranche.getFName() != sfTranche || tranche.isFieldPresent(sfShareMPTID) ||
                tranche.isFieldPresent(sfPrincipalOutstanding) ||
                tranche.isFieldPresent(sfInterestAccrued))
                return temMALFORMED;
            if (tranche[sfInterestRate] > lending::kMaxInterestRate.value())
                return temMALFORMED;
            if (tranche[sfSubordinationMinimum] >= kTenthBipsPerUnity.value())
                return temMALFORMED;
            if (auto const metadata = tranche[~sfMPTokenMetadata];
                metadata && (metadata->empty() || metadata->length() > kMaxMpTokenMetadataLength))
                return temMALFORMED;
        }
    }

    return tesSUCCESS;
}

TER
VaultCreate::preclaim(PreclaimContext const& ctx)
{
    auto const vaultAsset = ctx.tx[sfAsset];
    auto const account = ctx.tx[sfAccount];

    if (auto const ter = canAddHolding(ctx.view, vaultAsset))
        return ter;

    // Check for pseudo-account issuers - we do not want a vault to hold such
    // assets (e.g. MPT shares to other vaults or AMM LPTokens) as they would be
    // impossible to clawback (should the need arise)
    if (!vaultAsset.native())
    {
        if (isPseudoAccount(ctx.view, vaultAsset.getIssuer()))
            return tecWRONG_ASSET;
    }

    // Cannot create Vault for an Asset frozen for the vault owner
    if (isFrozen(ctx.view, account, vaultAsset))
        return vaultAsset.holds<Issue>() ? tecFROZEN : tecLOCKED;

    if (auto const domain = ctx.tx[~sfDomainID])
    {
        auto const sleDomain = ctx.view.read(keylet::permissionedDomain(*domain));
        if (!sleDomain)
            return tecOBJECT_NOT_FOUND;
    }

    auto const sequence = ctx.tx.getSeqProxy();
    if (auto const accountId = pseudoAccountAddress(ctx.view, keylet::vault(account, sequence).key);
        accountId == beast::kZero)
        return terADDRESS_COLLISION;

    // preflight enforces red >= sub + kMinInvestmentPeriod for closed-ended
    // vaults, so a past RedemptionDate always implies a strictly-earlier,
    // equally-past SubscriptionDate. The RedemptionDate arm below is therefore
    // defensive: it cannot be the sole cause of tecEXPIRED. It is kept to
    // preserve the invariant locally in case the preflight gap check is ever
    // weakened.
    if (hasExpired(ctx.view, ctx.tx[~sfSubscriptionDate]) ||
        hasExpired(ctx.view, ctx.tx[~sfRedemptionDate]))
        return tecEXPIRED;

    // FixedPrecision: AssetsMaximum must be exactly representable on the Vault's base grid,
    // otherwise associateAsset would silently round the cap the owner asked for. Legacy and
    // CashBasis Vaults keep their existing behavior.
    if (auto const assetMax = ctx.tx[~sfAssetsMaximum];
        assetMax && getVaultDefaultVersion(ctx.view.rules()) == VaultVersion::FixedPrecision)
    {
        int const baseScale =
            vaultBaseScale(vaultAsset, ctx.tx[~sfScale].value_or(kVaultDefaultIouScale));
        if (!isOnVaultBaseGrid(vaultAsset, *assetMax, baseScale))
        {
            JLOG(ctx.j.debug()) << "VaultCreate: AssetsMaximum " << *assetMax
                                << " is not representable at the Vault scale.";
            return tecPRECISION_LOSS;
        }
    }

    return tesSUCCESS;
}

TER
VaultCreate::doApply()
{
    // All return codes in `doApply` must be `tec`, `ter`, or `tes`.
    // As we move checks into `preflight` and `preclaim`,
    // we can consider downgrading them to `tef` or `tem`.

    auto const& tx = ctx_.tx;
    auto const applyViewContext = ctx_.getApplyViewContext();
    auto const sequence = tx.getSeqProxy();
    auto const owner = view().peek(keylet::account(accountID_));
    if (owner == nullptr)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    auto const vault = std::make_shared<SLE>(keylet::vault(accountID_, sequence));

    if (auto ter = dirLink(view(), accountID_, vault))
        return ter;
    // We will create Vault and PseudoAccount, hence increase OwnerCount by 2
    increaseOwnerCount(view(), owner, {}, 2, j_);
    if (preFeeBalance_ < accountReserve(view(), owner, j_))
        return tecINSUFFICIENT_RESERVE;

    auto maybePseudo = createPseudoAccount(view(), vault->key(), sfVaultID);
    if (!maybePseudo)
        return maybePseudo.error();  // LCOV_EXCL_LINE
    auto const& pseudo = *maybePseudo;
    AccountID const pseudoId = pseudo->at(sfAccount);
    auto const asset = tx[sfAsset];

    if (auto ter = addEmptyHolding(applyViewContext, pseudoId, preFeeBalance_, asset, j_);
        !isTesSuccess(ter))
        return ter;

    std::uint8_t const scale = (asset.holds<MPTIssue>() || asset.native())
        ? 0
        : ctx_.tx[~sfScale].value_or(kVaultDefaultIouScale);

    std::uint32_t mptFlags = 0;
    if (!tx.isFlag(tfVaultShareNonTransferable))
        mptFlags |= (lsfMPTCanEscrow | lsfMPTCanTrade | lsfMPTCanTransfer);
    if (tx.isFlag(tfVaultPrivate))
        mptFlags |= lsfMPTRequireAuth;

    // Note, here we are **not** creating an MPToken for the assets held in
    // the vault. That MPToken or TrustLine/RippleState is created above, in
    // addEmptyHolding. Here we are creating MPTokenIssuance for the shares
    // in the vault.
    //
    // Post-fixCleanup3_2_0: surface the vault pseudo's holding (MPToken
    // for MPT, RippleState for IOU) on the share via sfReferenceHolding.
    // XRP underlyings leave it unset.
    auto const referenceHolding = [&] -> std::optional<UInt256> {
        if (!view().rules().enabled(fixCleanup3_2_0) || asset.native())
            return std::nullopt;
        return asset.holds<MPTIssue>()
            ? keylet::mptoken(asset.get<MPTIssue>().getMptID(), pseudoId).key
            : keylet::trustLine(pseudoId, asset.get<Issue>()).key;
    }();
    auto const maybeShare = MPTokenIssuanceCreate::create(
        applyViewContext,
        j_,
        {
            .priorBalance = std::nullopt,
            .account = pseudoId,
            .sequence = 1,
            .flags = mptFlags,
            .assetScale = scale,
            .transferFee = std::nullopt,
            .metadata = tx[~sfMPTokenMetadata],
            .domainId = tx[~sfDomainID],
            .referenceHolding = referenceHolding,
        });
    if (!maybeShare)
        return maybeShare.error();  // LCOV_EXCL_LINE
    auto const& mptIssuanceID = *maybeShare;

    // Each tranche is its own issuance, after the equity share's sequence 1, with the
    // equity share's flags, scale and domain.
    STArray tranches{sfTranches};
    if (tx.isFieldPresent(sfTranches))
    {
        std::uint32_t sequence = 2;
        for (auto const& declared : tx.getFieldArray(sfTranches))
        {
            auto const maybeTranche = MPTokenIssuanceCreate::create(
                applyViewContext,
                j_,
                {
                    .priorBalance = std::nullopt,
                    .account = pseudoId,
                    .sequence = sequence++,
                    .flags = mptFlags,
                    .assetScale = scale,
                    .transferFee = std::nullopt,
                    .metadata = declared[~sfMPTokenMetadata],
                    .domainId = tx[~sfDomainID],
                    .referenceHolding = referenceHolding,
                });
            if (!maybeTranche)
                return maybeTranche.error();  // LCOV_EXCL_LINE

            auto tranche = STObject::makeInnerObject(sfTranche);
            tranche.at(sfShareMPTID) = *maybeTranche;
            tranche.at(sfInterestRate) = declared[sfInterestRate];
            tranche.at(sfSubordinationMinimum) = declared[sfSubordinationMinimum];
            tranches.push_back(std::move(tranche));
        }
    }

    vault->setFieldIssue(sfAsset, STIssue{sfAsset, asset});
    vault->at(sfFlags) = tx.getFlags() & tfVaultPrivate;
    vault->at(sfSequence) = sequence.value();
    vault->at(sfOwner) = accountID_;
    vault->at(sfAccount) = pseudoId;
    vault->at(sfAssetsTotal) = Number(0);
    vault->at(sfAssetsAvailable) = Number(0);
    vault->at(sfLossUnrealized) = Number(0);
    // Leave default values for AssetTotal and AssetAvailable, both zero.
    if (auto value = tx[~sfAssetsMaximum])
        vault->at(sfAssetsMaximum) = *value;
    vault->at(sfShareMPTID) = mptIssuanceID;
    if (auto value = tx[~sfData])
        vault->at(sfData) = *value;
    // Required field, default to vaultStrategyFirstComeFirstServe
    if (auto value = tx[~sfWithdrawalPolicy])
    {
        vault->at(sfWithdrawalPolicy) = *value;
    }
    else
    {
        vault->at(sfWithdrawalPolicy) = kVaultStrategyFirstComeFirstServe;
    }
    if (scale != 0u)
        vault->at(sfScale) = scale;
    if (!tranches.empty())
    {
        vault->setFieldArray(sfTranches, tranches);
        vault->at(~sfTrancheAccrualTime) = view().parentCloseTime().time_since_epoch().count();
    }
    VaultVersion const version = getVaultDefaultVersion(view().rules());
    if (version == VaultVersion::FixedPrecision)
    {
        vault->at(sfLEVersion) = std::to_underlying(VaultVersion::FixedPrecision);
        vault->at(sfYieldUnrealized) = Number(0);
        vault->at(sfAssetsDeployed) = Number(0);
    }
    else if (version == VaultVersion::CashBasis)
    {
        vault->at(sfLEVersion) = std::to_underlying(VaultVersion::CashBasis);
    }

    if (version != VaultVersion::Legacy)
    {
        auto const kind = getVaultKind(tx);
        vault->at(sfVaultKind) = std::to_underlying(kind);
        if (kind == VaultKind::ClosedEnded)
        {
            vault->at(sfSubscriptionDate) = tx[sfSubscriptionDate];
            vault->at(sfRedemptionDate) = tx[sfRedemptionDate];
        }
        else if (kind == VaultKind::Rolling)
        {
            vault->at(sfSubscriptionDate) = tx[sfSubscriptionDate];
            vault->at(sfDealingInterval) = tx[sfDealingInterval];
            vault->at(sfDealingWindow) = tx[sfDealingWindow];
        }

        // Accrual is the default where it is available: it is the model the
        // users of this protocol report under. Cash basis stays available on
        // request, and is the default otherwise.
        if (view().rules().enabled(featureVaultContinuousAccrual))
        {
            vault->at(sfAccountingMethod) = tx[~sfAccountingMethod].value_or(
                isAccrualAvailable(view().rules()) ? kVaultAccountingAccrual
                                                   : kVaultAccountingCash);
        }

        if (tx.isFieldPresent(sfDepositFee))
            vault->at(sfDepositFee) = tx[sfDepositFee];
        if (tx.isFieldPresent(sfRedemptionFee))
            vault->at(sfRedemptionFee) = tx[sfRedemptionFee];
        if (tx.isFieldPresent(sfRedemptionPeriod))
            vault->at(sfRedemptionPeriod) = tx[sfRedemptionPeriod];
    }
    view().insert(vault);

    // Explicitly create MPToken for the vault owner
    if (auto const err = authorizeMPToken(
            applyViewContext, preFeeBalance_, mptIssuanceID, accountID_, ctx_.journal);
        !isTesSuccess(err))
        return err;

    // If the vault is private, set the authorized flag for the vault owner
    if (tx.isFlag(tfVaultPrivate))
    {
        if (auto const err = authorizeMPToken(
                applyViewContext,
                preFeeBalance_,
                mptIssuanceID,
                pseudoId,
                ctx_.journal,
                {},
                accountID_);
            !isTesSuccess(err))
            return err;
    }

    associateAsset(*vault, asset);

    return tesSUCCESS;
}

void
VaultCreate::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
VaultCreate::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
