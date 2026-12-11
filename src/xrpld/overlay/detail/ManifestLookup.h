#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Manifest.h>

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
 * lookUp is called after a miss in the manifest cache, where a peer message
 * is received. It reads no ledger entry and verifies no signature: it
 * schedules one job for each validated ledger, and that job applies the
 * trusted copies to the cache. The message that missed is dropped, and a
 * later message finds the key in the cache.
 *
 * The job reads only the master copies of trusted validators, with
 * applyLedgerManifests. A reference names a trusted validator's current
 * signing key only when such a copy names it, so the reference of an
 * untrusted validator causes no read at its own keylet and no key expansion.
 *
 * A reference that no trusted copy names costs no ledger read: the lookup
 * adds at most one job for each validated ledger.
 *
 * @par Thread Safety
 *
 * May be called concurrently
 */
class ManifestLookup
{
private:
    ManifestCache& cache_;
    ValidatorList const& validators_;
    JobQueue& jobQueue_;
    beast::Journal const j_;

    // Guards appliedSeq_ and scheduledSeq_. Never held while a ledger entry is read or a
    // signature is verified.
    mutable std::mutex mutex_;

    // The latest validated ledger whose trusted copies are applied.
    std::optional<LedgerIndex> appliedSeq_;

    // The latest validated ledger for which a job was added.
    std::optional<LedgerIndex> scheduledSeq_;

    // Held by the job while it applies the copies of one ledger, so two jobs do not apply
    // copies at the same time. Never taken by lookUp.
    std::mutex applyMutex_;

public:
    /**
     * @param cache The validator manifest cache; must outlive the lookup
     * @param validators The validator list, which gives the trusted master
     *     keys; must outlive the lookup
     * @param jobQueue The queue that runs the job; must outlive the lookup
     * @param j Journal for logging
     */
    ManifestLookup(
        ManifestCache& cache,
        ValidatorList const& validators,
        JobQueue& jobQueue,
        beast::Journal j);

    /**
     * Returns the uov key form that `reference` names, after a miss in the
     * manifest cache.
     *
     * When `lastValidated` enables OnChainManifests and QuantumUOV and the
     * trusted copies of `lastValidated` are not yet applied, adds one job
     * that applies to the cache the manifests that `lastValidated` stores for
     * the trusted validators. Reads no ledger entry itself.
     *
     * @param reference The validator reference of a validation or a proposal
     * @param lastValidated The last validated ledger; the job holds it
     *
     * @return The key form, shared and not copied; null when no manifest in
     *     the cache names `reference`.
     */
    [[nodiscard]] uov::SharedKeyForm
    lookUp(PublicKey const& reference, std::shared_ptr<ReadView const> const& lastValidated);

private:
    // The job of lookUp: applies to the cache the manifests that `lastValidated` stores under
    // the trusted master keys, and records that `lastValidated` is applied.
    void
    applyLedger(ReadView const& lastValidated);
};

}  // namespace xrpl
