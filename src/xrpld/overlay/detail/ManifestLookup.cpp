#include <xrpld/overlay/detail/ManifestLookup.h>

#include <xrpld/app/misc/ValidatorList.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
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
#include <memory>
#include <mutex>
#include <utility>

namespace xrpl {

ManifestLookup::ManifestLookup(beast::Journal j) : j_(j)
{
}

std::shared_ptr<Blob const>
ManifestLookup::keyFromLedger(
    PublicKey const& reference,
    ReadView const& lastValidated,
    ManifestCache& cache,
    ValidatorList const& validators)
{
    if (!pq::isValidatorReference(reference.slice()))
        return {};

    if (auto form = cache.getSigningKeyForm(reference))
        return form;

    auto const& rules = lastValidated.rules();
    if (!rules.enabled(featureOnChainManifests) || !pq::isEnabled(rules))
        return {};

    auto const seq = lastValidated.header().seq;
    {
        std::scoped_lock const lock{missMutex_};
        if (auto const iter = misses_.find(reference); iter != misses_.end() && iter->second == seq)
            return {};
    }

    {
        std::scoped_lock const lock{appliedMutex_};
        if (appliedSeq_ != seq)
        {
            applyTrustedManifests(lastValidated, cache, validators);
            appliedSeq_ = seq;
        }
    }

    if (auto form = cache.getSigningKeyForm(reference))
        return form;

    std::scoped_lock const lock{missMutex_};
    if (misses_.size() >= kMissLimit)
        misses_.clear();
    misses_[reference] = seq;
    return {};
}

std::size_t
ManifestLookup::missCount() const
{
    std::scoped_lock const lock{missMutex_};
    return misses_.size();
}

void
ManifestLookup::applyTrustedManifests(
    ReadView const& lastValidated,
    ManifestCache& cache,
    ValidatorList const& validators)
{
    for (auto const& masterKey : validators.getTrustedMasterKeys())
    {
        auto const sle = lastValidated.read(keylet::manifest(masterKey));
        if (!sle || sle->getType() != ltMANIFEST)
            continue;

        // A stale copy is not rebuilt: rebuilding a uov manifest copies its key
        // forms, and applyManifest would refuse it as stale.
        if (cache.revoked(masterKey))
            continue;
        if (auto const held = cache.getSequence(masterKey);
            held && *held >= sle->getFieldU32(sfSequence))
            continue;

        auto manifest = manifestFromLedgerEntry(*sle, j_);
        if (!manifest)
        {
            JLOG(j_.warn()) << "Manifest stored for " << toNodePublicText(masterKey)
                            << " does not parse";
            continue;
        }

        // The copy is stored under the key of its master key. A uov master key
        // is named by SHA-512-half of its key form, so a copy whose key form
        // does not hash to the reference it is stored under is refused here.
        if (manifest->masterKey != masterKey)
        {
            JLOG(j_.warn()) << "Manifest stored for " << toNodePublicText(masterKey)
                            << " names another master key";
            continue;
        }

        if (!validatorKeysEnabled(*manifest, lastValidated.rules()))
            continue;

        // A trusted validator's manifest is applied Uncapped, so the cache keeps
        // its expanded uov signing key while the manifest is current.
        auto const disposition =
            cache.applyManifest(std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
        JLOG(j_.debug()) << "Manifest stored for " << toNodePublicText(masterKey) << ": "
                         << to_string(disposition);
    }
}

}  // namespace xrpl
