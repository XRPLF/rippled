#include <xrpl/tx/transactors/vault/VaultSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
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

#include <vector>

namespace xrpl {

bool
VaultSet::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!ctx.rules.enabled(featureVaultContinuousAccrual) &&
        (ctx.tx.isFieldPresent(sfDepositFee) || ctx.tx.isFieldPresent(sfRedemptionFee) ||
         ctx.tx.isFieldPresent(sfRedemptionPeriod)))
        return false;

    return !ctx.tx.isFieldPresent(sfDomainID) || ctx.rules.enabled(featurePermissionedDomains);
}

NotTEC
VaultSet::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfVaultID] == beast::kZero)
    {
        JLOG(ctx.j.debug()) << "VaultSet: zero/empty vault ID.";
        return temMALFORMED;
    }

    if (auto const data = ctx.tx[~sfData])
    {
        if (data->empty() || data->length() > kMaxDataPayloadLength)
        {
            JLOG(ctx.j.debug()) << "VaultSet: invalid data payload size.";
            return temMALFORMED;
        }
    }

    if (auto const assetMax = ctx.tx[~sfAssetsMaximum])
    {
        if (*assetMax < beast::kZero)
        {
            JLOG(ctx.j.debug()) << "VaultSet: invalid max assets.";
            return temMALFORMED;
        }
    }

    if (ctx.tx[~sfDepositFee].value_or(0) > kMaxVaultFee ||
        ctx.tx[~sfRedemptionFee].value_or(0) > kMaxVaultFee)
    {
        JLOG(ctx.j.debug()) << "VaultSet: fee above the maximum.";
        return temMALFORMED;
    }

    if (!ctx.tx.isFieldPresent(sfDomainID) && !ctx.tx.isFieldPresent(sfAssetsMaximum) &&
        !ctx.tx.isFieldPresent(sfData) && !ctx.tx.isFieldPresent(sfDepositFee) &&
        !ctx.tx.isFieldPresent(sfRedemptionFee) && !ctx.tx.isFieldPresent(sfRedemptionPeriod))
    {
        JLOG(ctx.j.debug()) << "VaultSet: nothing is being updated.";
        return temMALFORMED;
    }

    return tesSUCCESS;
}

TER
VaultSet::preclaim(PreclaimContext const& ctx)
{
    auto const vault = ctx.view.read(keylet::vault(ctx.tx[sfVaultID]));
    if (!vault)
        return tecNO_ENTRY;

    // Assert that submitter is the Owner.
    if (ctx.tx[sfAccount] != vault->at(sfOwner))
    {
        JLOG(ctx.j.debug()) << "VaultSet: account is not an owner.";
        return tecNO_PERMISSION;
    }

    // An AssetsMaximum out of range for the vault asset, e.g. XRP above
    // STAmount::kMaxNativeN, would throw when rounded to the asset.
    if (auto const assetMax = ctx.tx[~sfAssetsMaximum]; assetMax &&
        ctx.view.rules().enabled(fixCleanup3_5_0) &&
        !isRepresentable(vault->at(sfAsset), *assetMax))
    {
        JLOG(ctx.j.debug()) << "VaultSet: max assets out of range for the asset.";
        return tecPRECISION_LOSS;
    }

    auto const mptIssuanceID = (*vault)[sfShareMPTID];
    auto const sleIssuance = ctx.view.read(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
    {
        // LCOV_EXCL_START
        JLOG(ctx.j.error()) << "VaultSet: missing issuance of vault shares.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Holders bought their shares, and depositors signed their deposits, under
    // the fees in force; a raise applies to neither, so it is refused while any
    // share is outstanding. Lowering a fee is always allowed.
    if (sleIssuance->at(sfOutstandingAmount) != 0 &&
        (ctx.tx[~sfDepositFee].value_or(0) > vault->at(sfDepositFee) ||
         ctx.tx[~sfRedemptionFee].value_or(0) > vault->at(sfRedemptionFee)))
    {
        JLOG(ctx.j.debug()) << "VaultSet: fee raised while shares are outstanding.";
        return tecNO_PERMISSION;
    }

    if (auto const domain = ctx.tx[~sfDomainID])
    {
        // We can only set domain if private flag was originally set
        if (!vault->isFlag(lsfVaultPrivate))
        {
            JLOG(ctx.j.debug()) << "VaultSet: vault is not private";
            return tecNO_PERMISSION;
        }

        if (*domain != beast::kZero)
        {
            auto const sleDomain = ctx.view.read(keylet::permissionedDomain(*domain));
            if (!sleDomain)
                return tecOBJECT_NOT_FOUND;
        }

        // Sanity check only, this should be enforced by VaultCreate
        if (!sleIssuance->isFlag(lsfMPTRequireAuth))
        {
            // LCOV_EXCL_START
            JLOG(ctx.j.error()) << "VaultSet: issuance of vault shares is not private.";
            return tefINTERNAL;
            // LCOV_EXCL_STOP
        }
    }

    // With featureLendingProtocolV1_2, AssetsMaximum must be exactly
    // representable at the Vault's scale (the base grid on FixedPrecision
    // Vaults, the live scale on existing Legacy/CashBasis Vaults), otherwise
    // associateAsset would silently round the cap the owner asked for.
    if (auto const assetMax = ctx.tx[~sfAssetsMaximum];
        assetMax && ctx.view.rules().enabled(featureLendingProtocolV1_2))
    {
        if (auto const ter = checkAssetsMaximum(vault, *assetMax); !isTesSuccess(ter))
        {
            JLOG(ctx.j.debug()) << "VaultSet: AssetsMaximum " << *assetMax
                                << " is not representable at the Vault scale.";
            return ter;
        }
    }

    return tesSUCCESS;
}

TER
VaultSet::doApply()
{
    // All return codes in `doApply` must be `tec`, `ter`, or `tes`.
    // As we move checks into `preflight` and `preclaim`,
    // we can consider downgrading them to `tef` or `tem`.

    auto const& tx = ctx_.tx;

    // Update existing object.
    auto const vault = view().peek(keylet::vault(tx[sfVaultID]));
    if (!vault)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    auto const vaultAsset = vault->at(sfAsset);

    auto const mptIssuanceID = (*vault)[sfShareMPTID];
    auto const sleIssuance = view().peek(keylet::mptokenIssuance(mptIssuanceID));
    if (!sleIssuance)
    {
        // LCOV_EXCL_START
        JLOG(j_.error()) << "VaultSet: missing issuance of vault shares.";
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Update mutable flags and fields if given.
    if (tx.isFieldPresent(sfData))
        vault->at(sfData) = tx[sfData];
    if (tx.isFieldPresent(sfAssetsMaximum))
    {
        if (tx[sfAssetsMaximum] != 0 && tx[sfAssetsMaximum] < getAssetsTotal(vault))
            return tecLIMIT_EXCEEDED;
        vault->at(sfAssetsMaximum) = tx[sfAssetsMaximum];
    }

    // A holder's sfRedemptionAfter was stamped at their deposit and is left
    // alone, so a new period never reprices shares already held.
    if (auto const fee = tx[~sfDepositFee])
        vault->at(sfDepositFee) = *fee;
    if (auto const fee = tx[~sfRedemptionFee])
        vault->at(sfRedemptionFee) = *fee;
    if (auto const period = tx[~sfRedemptionPeriod])
        vault->at(sfRedemptionPeriod) = *period;

    if (auto const domainId = tx[~sfDomainID]; domainId)
    {
        // One domain governs every class: the equity share and each tranche.
        std::vector<SLE::pointer> issuances{sleIssuance};
        if (vault->isFieldPresent(sfTranches))
        {
            for (auto const& tranche : vault->getFieldArray(sfTranches))
            {
                auto const sleTranche = view().peek(keylet::mptokenIssuance(tranche[sfShareMPTID]));
                if (!sleTranche)
                    return tefINTERNAL;  // LCOV_EXCL_LINE
                issuances.push_back(sleTranche);
            }
        }
        for (auto const& issuance : issuances)
        {
            if (*domainId != beast::kZero)
            {
                // In VaultSet::preclaim we enforce that lsfVaultPrivate must have
                // been set in the vault. We currently do not support making such a
                // vault public (i.e. removal of lsfVaultPrivate flag). The
                // sfDomainID flag must be set in the MPTokenIssuance object and can
                // be freely updated.
                issuance->setFieldH256(sfDomainID, *domainId);
            }
            else if (issuance->isFieldPresent(sfDomainID))
            {
                issuance->makeFieldAbsent(sfDomainID);
            }
            view().update(issuance);
        }
    }

    // Note, we must update Vault object even if only DomainID is being updated
    // in Issuance object. Otherwise it's really difficult for Vault invariants
    // to verify the operation.
    view().update(vault);

    associateAsset(*vault, vaultAsset);

    return tesSUCCESS;
}

void
VaultSet::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
VaultSet::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
