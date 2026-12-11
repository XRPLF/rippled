#include <xrpld/overlay/detail/ManifestLookup.h>

#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/server/Manifest.h>

#include <memory>
#include <mutex>
#include <tuple>

namespace xrpl {

ManifestLookup::ManifestLookup(
    ManifestCache& cache,
    ValidatorList const& validators,
    JobQueue& jobQueue,
    beast::Journal j)
    : cache_(cache), validators_(validators), jobQueue_(jobQueue), j_(j)
{
}

uov::SharedKeyForm
ManifestLookup::lookUp(
    PublicKey const& reference,
    std::shared_ptr<ReadView const> const& lastValidated)
{
    if (!lastValidated)
        return {};

    auto const& rules = lastValidated->rules();
    if (!rules.enabled(featureOnChainManifests) || !rules.enabled(featureQuantumUOV))
        return {};

    auto const seq = lastValidated->header().seq;
    bool applied = false;
    {
        std::scoped_lock const lock(mutex_);
        applied = appliedSeq_ && *appliedSeq_ >= seq;
        if (!applied)
        {
            if (scheduledSeq_ && *scheduledSeq_ >= seq)
                return {};
            scheduledSeq_ = seq;
        }
    }

    if (!applied)
    {
        // The message that missed is dropped; a later one finds the key in the cache.
        // `this` is a member of OverlayImpl, and the job queue stops before the overlay is
        // destroyed.
        if (!jobQueue_.addJob(JtManifest, "LoadManifests", [this, lastValidated] {
                applyLedger(*lastValidated);
            }))
        {
            JLOG(j_.debug()) << "No job added for the manifests of ledger " << seq;
            std::scoped_lock const lock(mutex_);
            if (scheduledSeq_ == seq)
                scheduledSeq_.reset();
        }
        return {};
    }

    // The trusted copies of this ledger are applied. Look again: they can have been applied
    // after the caller looked.
    return cache_.getSigningKeyForm(reference);
}

void
ManifestLookup::applyLedger(ReadView const& lastValidated)
{
    auto const seq = lastValidated.header().seq;
    std::scoped_lock const applying(applyMutex_);
    {
        std::scoped_lock const lock(mutex_);
        if (appliedSeq_ && *appliedSeq_ >= seq)
            return;  // LCOV_EXCL_LINE reached only when the job of a later ledger runs first
    }

    // The lookup needs the manifests in the cache, not their count.
    std::ignore = applyLedgerManifests(cache_, lastValidated, validators_.getTrustedMasterKeys());

    std::scoped_lock const lock(mutex_);
    appliedSeq_ = seq;
}

}  // namespace xrpl
