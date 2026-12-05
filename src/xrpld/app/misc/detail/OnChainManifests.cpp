#include <xrpld/app/misc/OnChainManifests.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <cstddef>
#include <exception>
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

std::optional<PublicKey>
applyLedgerSigningKey(ManifestCache& cache, ReadView const& view, PublicKey const& signingKey)
{
    return cache.applyLedgerSigningKey(
        [&view](Keylet const& k) { return view.read(k); }, view.header().seq, signingKey);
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
        return {ManifestIngressFee::Refused, "server is amendment blocked"};
    if (!registry.getLedgerMaster().getValidatedLedger())
        return {ManifestIngressFee::Refused, "no validated ledger"};

    auto const open = registry.getOpenLedger().current();

    try
    {
        auto const fee = tx[sfFee].xrp();
        auto const& manifest = tx.peekAtField(sfManifest).downcast<STObject>();

        // A transaction is priced from the parent of the ledger it is applied
        // to. Here that is the open ledger, whose fees() are its parent's:
        // exactly what preclaim enforces. A wrapper priced for any other fee
        // setting cannot apply on this server, so it is not worth verifying,
        // and no remembered setting widens the set of txids that reach
        // manifest signature checks.
        if (auto const canonical = canonicalSetManifestFee(open->fees().base, manifest);
            canonical && *canonical == fee)
            return {ManifestIngressFee::Canonical, {}};
    }
    catch (std::exception const&)
    {
        // Malformed Fee or manifest: leave it to checkValidity()'s shape
        // check, which rejects it as a bad envelope.
        return {ManifestIngressFee::NotApplicable, {}};
    }

    return {
        ManifestIngressFee::Refused,
        "Fee is not the canonical SetManifest fee for this server's open ledger"};
}

}  // namespace xrpl
