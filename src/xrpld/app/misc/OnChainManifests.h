#pragma once

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/apply.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

class LedgerMaster;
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
 * @par Thread Safety
 *
 * May be called concurrently
 *
 * @see ManifestCache::applyLedger
 */
[[nodiscard]] LedgerManifests
applyLedgerManifests(
    ManifestCache& cache,
    ReadView const& view,
    HashSet<PublicKey> const& masterKeys);

/**
 * Resolve an ephemeral signing key from the manifest copy stored in the last
 * validated ledger.
 *
 * Servers agree on a validated ledger and can differ on an open ledger, so
 * the open ledger is not read. Nothing is read while the validated ledger
 * does not have OnChainManifests enabled, or when there is no validated
 * ledger.
 *
 * @param cache The manifest cache to update
 * @param ledgerMaster Gives the last validated ledger
 * @param signingKey Ephemeral public key to resolve
 *
 * @return the master key now associated with `signingKey`, if any
 *
 * @par Thread Safety
 *
 * May be called concurrently
 *
 * @see ManifestCache::applyLedgerSigningKey
 */
[[nodiscard]] std::optional<PublicKey>
applyLedgerSigningKey(
    ManifestCache& cache,
    LedgerMaster& ledgerMaster,
    PublicKey const& signingKey);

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
     * A canonically shaped envelope whose Fee is not the canonical Fee for
     * this server's open ledger. Drop without verifying the manifest. Not a
     * bad signature: the same bytes may be canonical on another node, or
     * here once this node reaches the fee setting they were built for.
     */
    Refused,
    /**
     * A canonically shaped envelope whose Fee this server cannot judge: the
     * server is amendment blocked or has no validated ledger. Drop without
     * verifying the manifest. The cause is the state of this server.
     */
    NoTrustedFee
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
 * @param registry The service registry of this server
 * @param tx The transaction received
 * @param rules The rules that decide whether OnChainManifests is enabled
 *
 * @return the outcome and, if Refused or NoTrustedFee, a reason
 *
 * @par Thread Safety
 *
 * May be called concurrently
 */
[[nodiscard]] std::pair<ManifestIngressFee, std::string>
checkManifestIngressFee(ServiceRegistry& registry, STTx const& tx, Rules const& rules);

/**
 * Why checkIngressValidity refused a transaction.
 */
enum class IngressRefusal {
    /**
     * Not refused.
     */
    None,
    /**
     * The signature or the local checks failed. This verdict is final.
     */
    Invalid,
    /**
     * ManifestIngressFee::Refused.
     */
    FeeMismatch,
    /**
     * ManifestIngressFee::NoTrustedFee.
     */
    NoTrustedFee,
    /**
     * A canonical SetManifest envelope while OnChainManifests is not enabled,
     * or while QuantumUOV is not enabled and its manifest holds a uov key
     * form. The same transaction ID can verify once the amendment is enabled.
     */
    BeforeActivation
};

/**
 * The verdict of checkIngressValidity.
 */
struct IngressValidity
{
    Validity validity;       ///< Validity::SigBad for each refusal but a failed local check.
    std::string reason;      ///< Empty when `validity` is Validity::Valid.
    IngressRefusal refusal;  ///< IngressRefusal::None only when `validity` is Validity::Valid.
};

/**
 * Checks a transaction received from a client or a peer.
 *
 * Runs checkManifestIngressFee() before checkValidity(), which does not check
 * the Fee because the transactor engine calls it without a ledger. Only a
 * refusal of IngressRefusal::Invalid is a reason to mark the transaction bad
 * or to charge for an invalid signature. No signature is verified for any
 * other refusal.
 *
 * @param registry The service registry of this server
 * @param tx The transaction received
 * @param rules The rules for both checks, so they agree on whether
 *     OnChainManifests is enabled
 * @param pqKeyLedger The ledger that checkValidity() reads PQPublicKey entries
 *     from, or null
 *
 * @return the validity, the reason for a refusal, and its cause
 *
 * @par Thread Safety
 *
 * May be called concurrently
 */
[[nodiscard]] IngressValidity
checkIngressValidity(
    ServiceRegistry& registry,
    STTx const& tx,
    Rules const& rules,
    std::shared_ptr<ReadView const> const& pqKeyLedger = nullptr);

}  // namespace xrpl
