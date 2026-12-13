#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace xrpl {

class JobQueue;
class ValidatorList;

/**
 * Finds the uov key form that a validator reference names, in the manifests
 * that the last validated ledger stores (OnChainManifests).
 *
 * A validation or a proposal by a uov signing key carries the 33 byte
 * validator reference of that key. When no manifest in the cache names the
 * reference, its manifest can be in the ledger: SetManifest stores each
 * manifest under keylet::manifest of its master key and of its signing key.
 *
 * keyFromLedger runs where a peer message is received. It reads no ledger
 * entry and verifies no signature: on a miss it schedules one job for each
 * validated ledger, and that job applies the trusted copies to the cache. The
 * message that missed is dropped, and a later message finds the key in the
 * cache.
 *
 * The job reads only the master copies of trusted validators. A reference
 * names a trusted validator's current signing key only when such a copy
 * names it, so the reference of an untrusted validator causes no read at its
 * own keylet and no key expansion. Before it uses a copy, the job checks that
 * the master key the copy holds is the key it is stored under: for a uov
 * master key, SHA-512-half of the key form equals the reference.
 * ManifestCache::applyManifest then verifies the master and the signing
 * signatures, and keeps the expanded signing key, because a trusted
 * validator's manifest is applied Uncapped. A copy that is refused is not
 * parsed again until its master key stores a copy with another sequence.
 *
 * A reference that is not found after the job for a validated ledger is kept
 * in a negative cache for that ledger, so the same reference is not looked up
 * again until the next validated ledger. The negative cache holds at most
 * @ref kMissLimit references.
 *
 * @par Thread Safety
 *
 * May be called concurrently
 */
class ManifestLookup
{
public:
    /**
     * The most references the negative cache holds, as
     * ManifestCache::kProbeLimit. The cache is cleared when it is full: a
     * cleared entry costs one more lookup.
     */
    static constexpr std::size_t kMissLimit = ManifestCache::kProbeLimit;

    /**
     * @param j Journal for logging
     */
    explicit ManifestLookup(beast::Journal j);

    /**
     * Returns the uov key form that `reference` names.
     *
     * Looks in `cache`. On a miss, when `lastValidated` enables
     * OnChainManifests and QuantumUOV and the trusted copies of
     * `lastValidated` are not yet applied, adds one job to `jobQueue` that
     * applies to `cache` the manifests that `lastValidated` stores for the
     * trusted validators of `validators`. Reads no ledger entry itself.
     *
     * @param reference The key of a validation or a proposal
     * @param lastValidated The last validated ledger; the job holds it
     * @param cache The validator manifest cache; must outlive the job
     * @param validators The validator list, which gives the trusted master
     *     keys; must outlive the job
     * @param jobQueue The queue that runs the job
     *
     * @return The key form, shared and not copied; null when `reference` is
     *     not a validator reference, or no manifest in `cache` names it.
     */
    [[nodiscard]] std::shared_ptr<Blob const>
    keyFromLedger(
        PublicKey const& reference,
        std::shared_ptr<ReadView const> const& lastValidated,
        ManifestCache& cache,
        ValidatorList const& validators,
        JobQueue& jobQueue);

    /**
     * Returns the number of references in the negative cache.
     */
    [[nodiscard]] std::size_t
    missCount() const;

private:
    /**
     * The job of keyFromLedger: applies to `cache` the manifests that
     * `lastValidated` stores under the trusted master keys, when they are
     * newer than the ones `cache` holds, and records that `lastValidated` is
     * applied.
     */
    void
    applyLedger(
        ReadView const& lastValidated,
        ManifestCache& cache,
        ValidatorList const& validators);

    /**
     * Applies to `cache` the manifests that `lastValidated` stores under the
     * trusted master keys. Called with appliedMutex_ held.
     */
    void
    applyTrustedManifests(
        ReadView const& lastValidated,
        ManifestCache& cache,
        ValidatorList const& validators);

    beast::Journal const j_;

    /**
     * Guards misses_, appliedSeq_ and scheduledSeq_. Never held while a
     * ledger entry is read or a signature is verified.
     */
    std::mutex mutable stateMutex_;

    /**
     * References not found, with the validated ledger they were looked up in.
     */
    HashMap<PublicKey, LedgerIndex> misses_;

    /**
     * The latest validated ledger whose trusted copies are applied.
     */
    std::optional<LedgerIndex> appliedSeq_;

    /**
     * The latest validated ledger for which a job was added.
     */
    std::optional<LedgerIndex> scheduledSeq_;

    /**
     * Held by the job while it applies the copies of one ledger, so two jobs
     * do not apply copies at the same time. Never taken by keyFromLedger.
     */
    std::mutex appliedMutex_;

    /**
     * For each trusted master key, the sequence of its last copy that was
     * refused, so the copy is not parsed and verified again for each
     * validated ledger. Guarded by appliedMutex_.
     */
    HashMap<PublicKey, std::uint32_t> refused_;
};

}  // namespace xrpl
