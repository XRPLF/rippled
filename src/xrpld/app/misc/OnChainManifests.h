#pragma once

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

class ServiceRegistry;

/**
 * Ingest the manifests stored in `view` for the given master keys.
 *
 * @param cache The manifest cache to update
 * @param view The ledger to read
 * @param masterKeys Trusted master public keys to probe for
 *
 * @return the number of manifests newly accepted, and the keys for which
 *     `cache` holds a newer manifest than `view`
 *
 * @see ManifestCache::applyLedger
 */
[[nodiscard]] LedgerManifests
applyLedgerManifests(
    ManifestCache& cache,
    ReadView const& view,
    HashSet<PublicKey> const& masterKeys);

/**
 * Resolve an ephemeral signing key from the manifest copy stored in `view`.
 *
 * @param cache The manifest cache to update
 * @param view The ledger to read
 * @param signingKey Ephemeral public key to resolve
 *
 * @return the master key now associated with `signingKey`, if any
 *
 * @see ManifestCache::applyLedgerSigningKey
 */
[[nodiscard]] std::optional<PublicKey>
applyLedgerSigningKey(ManifestCache& cache, ReadView const& view, PublicKey const& signingKey);

/**
 * Ingress fee outcome for a manifest-authorized SetManifest.
 *
 * @see checkManifestIngressFee
 */
enum class ManifestIngressFee {
    /**
     * Not a manifest-authorized SetManifest, or the amendment is not
     * enabled; checkValidity applies as usual.
     */
    NotApplicable,
    /**
     * The Fee is canonical for the ledger this server would apply it to.
     */
    Canonical,
    /**
     * A canonically shaped envelope whose Fee cannot be confirmed here. Drop
     * without verifying the manifest. Not a bad signature: the same bytes
     * may be canonical on another node, or here once this node reaches the
     * fee setting they were built for.
     */
    Refused
};

/**
 * Checks an unsigned SetManifest's Fee before any manifest signature work.
 *
 * The canonical Fee follows the voted base fee of the parent of the ledger
 * a transaction is applied to. Ingress accepts exactly the value for this
 * server's open ledger, priced from its parent: the same value preclaim
 * enforces, so nothing that passes here is refused there for its Fee. A
 * server with no validated ledger, or one that is amendment blocked, has no
 * trustworthy base and refuses.
 *
 * Every ingress caller runs this before checkValidity(), which does not check
 * the Fee because the transactor engine calls it without a ledger. A Refused
 * result must be dropped without marking the transaction bad or charging for
 * an invalid signature.
 *
 * @param registry The service registry of this server
 * @param tx The transaction received
 * @param rules The rules the caller passes to checkValidity(); they decide
 *     whether OnChainManifests is enabled, so both checks agree
 *
 * @return the outcome and, if Refused, a reason
 */
[[nodiscard]] std::pair<ManifestIngressFee, std::string>
checkManifestIngressFee(ServiceRegistry& registry, STTx const& tx, Rules const& rules);

}  // namespace xrpl
