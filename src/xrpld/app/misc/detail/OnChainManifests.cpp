#include <xrpld/app/misc/OnChainManifests.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

LedgerManifests
applyLedgerManifests(
    ManifestCache& cache,
    ReadView const& view,
    HashSet<PublicKey> const& masterKeys)
{
    return cache.applyLedger([&view](Keylet const& k) { return view.read(k); }, masterKeys);
}

std::optional<std::pair<std::uint32_t, STTx>>
makeHeldManifestTx(
    ManifestCache const& cache,
    PublicKey const& masterKey,
    std::uint32_t networkID,
    XRPAmount base,
    beast::Journal j)
{
    auto const held = cache.getRawManifest(masterKey);
    if (!held)
        return std::nullopt;

    auto tx = makeSetManifestTx(makeSlice(held->second), networkID, base, j);
    if (!tx)
        return std::nullopt;

    return std::make_pair(held->first, std::move(*tx));
}

std::optional<PublicKey>
validatorSigningReference(
    ReadView const& validated,
    PublicKey const& masterKey,
    PublicKey const& signingKey,
    beast::Journal j)
{
    if (!validated.rules().enabled(featureQuantum) ||
        !validated.rules().enabled(featureOnChainManifests))
        return std::nullopt;

    auto reference = validatorReference(signingKey);
    if (!reference)
        return std::nullopt;

    auto const sle = validated.read(keylet::manifest(masterKey));
    if (!sle)
        return std::nullopt;

    // The entry at the key of a master key can be the signing copy of another
    // manifest, so the manifest's own keys are compared.
    auto const manifest = deserializeManifest(sle->at(sfManifestData), j);
    if (!manifest || manifest->masterKey != masterKey || manifest->signingKey != signingKey)
        return std::nullopt;

    return reference;
}

std::optional<std::pair<std::uint32_t, STTx>>
makeHeldManifestTx(
    ManifestCache const& cache,
    PublicKey const& masterKey,
    std::uint32_t networkID,
    XRPAmount base,
    beast::Journal j)
{
    auto const held = cache.getRawManifest(masterKey);
    if (!held)
        return std::nullopt;

    auto tx = makeSetManifestTx(makeSlice(held->second), networkID, base, j);
    if (!tx)
        return std::nullopt;

    return std::make_pair(held->first, std::move(*tx));
}

std::optional<PublicKey>
applyLedgerSigningKey(ManifestCache& cache, LedgerMaster& ledgerMaster, PublicKey const& signingKey)
{
    // The cache calls the reader at most one time for each key and ledger
    // sequence, so a repeated validation reads no ledger.
    return cache.applyLedgerSigningKey(
        [&ledgerMaster](Keylet const& k) -> std::shared_ptr<SLE const> {
            auto const ledger = ledgerMaster.getValidatedLedger();
            if (!ledger || !ledger->rules().enabled(featureOnChainManifests))
                return nullptr;
            return ledger->read(k);
        },
        ledgerMaster.getValidLedgerIndex(),
        signingKey);
}

std::pair<ManifestIngressFee, std::string>
checkManifestIngressFee(ServiceRegistry& registry, STTx const& tx, Rules const& rules)
{
    if (!rules.enabled(featureOnChainManifests) || !hasManifestAuthorityMarkers(tx))
        return {ManifestIngressFee::NotApplicable, {}};

    // A non-canonical shape can never become valid, so it is not a fee miss:
    // leave it to checkValidity(), which rejects it as a bad envelope.
    if (!hasCanonicalSetManifestShape(tx, registry.getNetworkIDService().getNetworkID()))
        return {ManifestIngressFee::NotApplicable, {}};

    // An amendment-blocked node's open ledger may sit on history the network
    // is not validating, and with no validated ledger there is no agreed base
    // at all. Neither is a reason to spend manifest crypto finding out.
    if (registry.getOPs().isAmendmentBlocked())
        return {ManifestIngressFee::NoTrustedFee, "server is amendment blocked"};
    if (!registry.getLedgerMaster().getValidatedLedger())
        return {ManifestIngressFee::NoTrustedFee, "no validated ledger"};

    // A transaction is priced from the parent of the ledger it is applied to.
    // Here that is the open ledger, whose fees() are its parent's: exactly
    // what preclaim enforces. A wrapper priced for any other fee setting
    // cannot apply on this server, so it is not worth verifying, and no
    // remembered setting widens the set of txids that reach manifest
    // signature checks. The shape check read the Fee and the manifest, so
    // neither read throws here.
    auto const open = registry.getOpenLedger().current();
    auto const fee = tx[sfFee].xrp();  // LCOV_EXCL_LINE the shape check found an XRP Fee
    if (auto const canonical = canonicalSetManifestFee(
            open->fees().base, tx.peekAtField(sfManifest).downcast<STObject>());
        canonical && *canonical == fee)
        return {ManifestIngressFee::Canonical, {}};

    return {
        ManifestIngressFee::Refused,
        "Fee is not the canonical SetManifest fee for this server's open ledger"};
}

IngressValidity
checkIngressValidity(
    ServiceRegistry& registry,
    STTx const& tx,
    Rules const& rules,
    ReadView const* pqKeyLedger)
{
    auto [fee, feeReason] = checkManifestIngressFee(registry, tx, rules);
    if (fee == ManifestIngressFee::NoTrustedFee)
        return {Validity::SigBad, std::move(feeReason), IngressRefusal::NoTrustedFee};
    if (fee == ManifestIngressFee::Refused)
        return {Validity::SigBad, std::move(feeReason), IngressRefusal::FeeMismatch};

    auto const networkID = registry.getNetworkIDService().getNetworkID();
    if (isSetManifestBeforeActivation(tx, rules, networkID))
    {
        return {
            Validity::SigBad, "OnChainManifests is not enabled.", IngressRefusal::BeforeActivation};
    }

    auto [validity, reason] =
        checkValidity(registry.getHashRouter(), tx, rules, networkID, pqKeyLedger);
    return {
        validity,
        std::move(reason),
        validity == Validity::Valid ? IngressRefusal::None : IngressRefusal::Invalid};
}

}  // namespace xrpl
