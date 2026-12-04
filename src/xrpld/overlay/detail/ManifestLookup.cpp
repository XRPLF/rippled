#include <xrpld/overlay/detail/ManifestLookup.h>

#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>

namespace xrpl {

ManifestLookup::ManifestLookup(beast::Journal j) : j_(j)
{
}

std::shared_ptr<Blob const>
ManifestLookup::keyFromLedger(
    PublicKey const& reference,
    std::shared_ptr<ReadView const> const& lastValidated,
    ManifestCache& cache,
    ValidatorList const& validators,
    JobQueue& jobQueue)
{
    if (!pq::isValidatorReference(reference.slice()))
        return {};

    if (auto form = cache.getSigningKeyForm(reference))
        return form;

    if (!lastValidated)
        return {};

    auto const& rules = lastValidated->rules();
    if (!rules.enabled(featureOnChainManifests) || !pq::isEnabled(rules))
        return {};

    auto const seq = lastValidated->header().seq;
    bool applied = false;
    {
        std::scoped_lock const lock{stateMutex_};
        if (auto const iter = misses_.find(reference); iter != misses_.end() && iter->second == seq)
            return {};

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
        if (!jobQueue.addJob(
                JtManifest, "ManifestLookup", [this, lastValidated, &cache, &validators] {
                    applyLedger(*lastValidated, cache, validators);
                }))
        {
            std::scoped_lock const lock{stateMutex_};
            if (scheduledSeq_ == seq)
                scheduledSeq_.reset();
        }
        return {};
    }

    // The trusted copies of this ledger are applied. Look again: they can have been applied
    // after the first look.
    if (auto form = cache.getSigningKeyForm(reference))
        return form;

    std::scoped_lock const lock{stateMutex_};
    if (misses_.size() >= kMissLimit)
        misses_.clear();
    misses_[reference] = seq;
    return {};
}

std::size_t
ManifestLookup::missCount() const
{
    std::scoped_lock const lock{stateMutex_};
    return misses_.size();
}

void
ManifestLookup::applyLedger(
    ReadView const& lastValidated,
    ManifestCache& cache,
    ValidatorList const& validators)
{
    auto const seq = lastValidated.header().seq;
    std::scoped_lock const applying{appliedMutex_};
    {
        std::scoped_lock const lock{stateMutex_};
        if (appliedSeq_ && *appliedSeq_ >= seq)
            return;
    }

    applyTrustedManifests(lastValidated, cache, validators);

    std::scoped_lock const lock{stateMutex_};
    appliedSeq_ = seq;
}

void
ManifestLookup::applyTrustedManifests(
    ReadView const& lastValidated,
    ManifestCache& cache,
    ValidatorList const& validators)
{
    auto const trusted = validators.getTrustedMasterKeys();
    std::erase_if(refused_, [&](auto const& entry) { return !trusted.contains(entry.first); });

    for (auto const& masterKey : trusted)
    {
        auto const sle = lastValidated.read(keylet::manifest(masterKey));
        if (!sle || sle->getType() != ltMANIFEST)
            continue;

        // A stale copy is not rebuilt: rebuilding a uov manifest copies its key
        // forms, and applyManifest would refuse it as stale.
        if (cache.revoked(masterKey))
            continue;
        auto const sequence = sle->getFieldU32(sfSequence);
        if (auto const held = cache.getSequence(masterKey); held && *held >= sequence)
            continue;

        // A copy refused before is not parsed and verified again.
        if (auto const iter = refused_.find(masterKey);
            iter != refused_.end() && iter->second == sequence)
            continue;

        auto const refuse = [&](std::string_view reason) {
            refused_[masterKey] = sequence;
            JLOG(j_.warn()) << "Manifest stored for " << toNodePublicText(masterKey) << " "
                            << reason;
        };

        auto manifest = manifestFromLedgerEntry(*sle, j_);
        if (!manifest)
        {
            refuse("does not parse");
            continue;
        }

        // The copy is stored under the key of its master key. A uov master key
        // is named by SHA-512-half of its key form, so a copy whose key form
        // does not hash to the reference it is stored under is refused here.
        if (manifest->masterKey != masterKey)
        {
            refuse("names another master key");
            continue;
        }

        if (!validatorKeysEnabled(*manifest, lastValidated.rules()))
        {
            refuse("has a key the rules do not accept");
            continue;
        }

        // A trusted validator's manifest is applied Uncapped, so the cache keeps
        // its expanded uov signing key while the manifest is current.
        auto const disposition =
            cache.applyManifest(std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
        if (disposition != ManifestDisposition::Accepted)
        {
            refuse(to_string(disposition));
            continue;
        }
        refused_.erase(masterKey);
        JLOG(j_.debug()) << "Manifest stored for " << toNodePublicText(masterKey) << " applied";
    }
}

}  // namespace xrpl
