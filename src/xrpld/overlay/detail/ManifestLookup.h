#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>

namespace xrpl {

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
 * The lookup reads only the master copies of trusted validators. A reference
 * names a trusted validator's current signing key only when such a copy
 * names it, so the reference of an untrusted validator causes no read at its
 * own keylet and no key expansion. The trusted copies are read at most once
 * for each validated ledger. Before it uses a copy, the lookup checks that the
 * master key the copy holds is the key it is stored under: for a uov master
 * key, SHA-512-half of the key form equals the reference.
 * ManifestCache::applyManifest then verifies the master and the signing
 * signatures, and keeps the expanded signing key, because a trusted
 * validator's manifest is applied Uncapped.
 *
 * A reference that is not found is kept in a negative cache for the
 * validated ledger it was looked up in, so the same reference is not looked
 * up again until the next validated ledger. The negative cache holds at most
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
     * Looks in `cache` first. On a miss, and when `lastValidated` enables
     * OnChainManifests and QuantumUOV, applies to `cache` the manifests that
     * `lastValidated` stores for the trusted validators of `validators`, and
     * then looks in `cache` again.
     *
     * @param reference The key of a validation or a proposal
     * @param lastValidated The last validated ledger
     * @param cache The validator manifest cache
     * @param validators The validator list, which gives the trusted master keys
     *
     * @return The key form, shared and not copied; null when `reference` is
     *     not a validator reference, or no current manifest names it.
     */
    [[nodiscard]] std::shared_ptr<Blob const>
    keyFromLedger(
        PublicKey const& reference,
        ReadView const& lastValidated,
        ManifestCache& cache,
        ValidatorList const& validators);

    /**
     * Returns the number of references in the negative cache.
     */
    [[nodiscard]] std::size_t
    missCount() const;

private:
    /**
     * Applies to `cache` the manifests that `lastValidated` stores under the
     * trusted master keys, when they are newer than the ones `cache` holds.
     */
    void
    applyTrustedManifests(
        ReadView const& lastValidated,
        ManifestCache& cache,
        ValidatorList const& validators);

    beast::Journal const j_;

    /**
     * References not found, with the validated ledger they were looked up in.
     */
    HashMap<PublicKey, LedgerIndex> misses_;
    std::mutex mutable missMutex_;

    /**
     * The validated ledger whose trusted manifests were last applied. Held
     * while they are applied, so concurrent misses wait for that read and
     * then find its result in the cache.
     */
    std::optional<LedgerIndex> appliedSeq_;
    std::mutex appliedMutex_;
};

}  // namespace xrpl
