#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/manifest.h>
#include <test/overlay/ValidatorTrust.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/overlay/detail/ManifestLookup.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Fees.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/Manifest.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>

namespace xrpl::test {

// ManifestLookup finds the key form of a validator reference in the manifests that the last
// validated ledger holds for the trusted master keys.
class ManifestLookup_test : public beast::unit_test::Suite
{
    // A ledger that records the keys of the entries read from it. With `seq`, it reports that
    // ledger sequence, as a later validated ledger with the same entries would. With `gate`, each
    // read waits until the gate is ready.
    class ReadRecordingView final : public ReadView
    {
    public:
        explicit ReadRecordingView(
            ReadView const& base,
            std::optional<LedgerIndex> seq = std::nullopt,
            std::shared_future<void> gate = {})
            : base_(base), header_(base.header()), gate_(std::move(gate))
        {
            if (seq)
                header_.seq = *seq;
        }

        [[nodiscard]] bool
        wasRead(Keylet const& k) const
        {
            return reads_.contains(k.key);
        }

        [[nodiscard]] std::size_t
        readCount() const
        {
            return reads_.size();
        }

        // The number of calls of read(), which counts a key again each time it is read.
        [[nodiscard]] std::size_t
        readCalls() const
        {
            return readCalls_;
        }

        [[nodiscard]] LedgerHeader const&
        header() const override
        {
            return header_;
        }

        [[nodiscard]] bool
        open() const override
        {
            return base_.open();
        }

        [[nodiscard]] Fees const&
        fees() const override
        {
            return base_.fees();
        }

        [[nodiscard]] Rules const&
        rules() const override
        {
            return base_.rules();
        }

        [[nodiscard]] bool
        exists(Keylet const& k) const override
        {
            return base_.exists(k);
        }

        [[nodiscard]] std::optional<key_type>
        succ(key_type const& key, std::optional<key_type> const& last) const override
        {
            return base_.succ(key, last);
        }

        [[nodiscard]] SLE::const_pointer
        read(Keylet const& k) const override
        {
            reads_.insert(k.key);
            ++readCalls_;
            if (gate_.valid())
                gate_.wait();
            return base_.read(k);
        }

        [[nodiscard]] std::unique_ptr<SlesType::IterBase>
        slesBegin() const override
        {
            return base_.slesBegin();
        }

        [[nodiscard]] std::unique_ptr<SlesType::IterBase>
        slesEnd() const override
        {
            return base_.slesEnd();
        }

        [[nodiscard]] std::unique_ptr<SlesType::IterBase>
        slesUpperBound(key_type const& key) const override
        {
            return base_.slesUpperBound(key);
        }

        [[nodiscard]] std::unique_ptr<TxsType::IterBase>
        txsBegin() const override
        {
            return base_.txsBegin();
        }

        [[nodiscard]] std::unique_ptr<TxsType::IterBase>
        txsEnd() const override
        {
            return base_.txsEnd();
        }

        [[nodiscard]] bool
        txExists(key_type const& key) const override
        {
            return base_.txExists(key);
        }

        [[nodiscard]] TxType
        txRead(key_type const& key) const override
        {
            return base_.txRead(key);
        }

    private:
        ReadView const& base_;
        LedgerHeader header_;
        std::shared_future<void> gate_;
        mutable std::unordered_set<uint256, beast::Uhash<>> reads_;
        mutable std::size_t readCalls_ = 0;
    };

    // Looks `reference` up as a peer message does: in `cache`, then with `lookup`, which uses
    // `cache`. On a miss, runs the job the miss added and looks again, as the next message
    // would.
    static uov::SharedKeyForm
    lookUp(
        jtx::Env& env,
        ManifestLookup& lookup,
        PublicKey const& reference,
        std::shared_ptr<ReadView const> const& view,
        ManifestCache const& cache)
    {
        if (auto form = cache.getSigningKeyForm(reference))
            return form;
        if (auto form = lookup.lookUp(reference, view))
            return form;
        env.app().getJobQueue().rendezvous();
        if (auto form = cache.getSigningKeyForm(reference))
            return form;
        return lookup.lookUp(reference, view);
    }

    // The count of key expansions of the process, read when no job of `env` runs, so that no
    // job expands a key between two reads.
    static std::uint64_t
    expansionCount(jtx::Env& env)
    {
        env.app().getJobQueue().rendezvous();
        return uov::detail::expansionCount();
    }

    // A trusted validator with a uov master key and an untrusted one with a classical master
    // key over a uov signing key, and the validated ledger that holds the manifest of each.
    struct PublishedValidators
    {
        jtx::UOVValidatorKey trustedMaster;
        jtx::UOVValidatorKey trustedSigning;
        std::pair<PublicKey, SecretKey> untrustedMaster;
        jtx::UOVValidatorKey untrustedSigning;
        std::shared_ptr<ReadView const> validated;
    };

    // Both validators publish with SetManifest, the ledger closes, and the first is trusted.
    // `validated` is null when the server has no validated ledger.
    PublishedValidators
    publishValidators(jtx::Env& env)
    {
        PublishedValidators v{
            .trustedMaster = jtx::uovKey(0),
            .trustedSigning = jtx::uovKey(1),
            .untrustedMaster = randomKeyPair(KeyType::Ed25519),
            .untrustedSigning = jtx::uovKey(2),
            .validated = nullptr,
        };
        jtx::fundMasterAccount(env, v.trustedMaster.reference);
        jtx::fundMasterAccount(env, v.untrustedMaster.first);
        {
            auto const result = jtx::submitManifest(
                                    env,
                                    jtx::uovMasterManifest(
                                        v.trustedMaster, v.trustedSigning, 1))[jss::engine_result]
                                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        {
            auto const result =
                jtx::submitManifest(
                    env,
                    jtx::uovValidatorManifest(
                        v.untrustedMaster, v.untrustedSigning, 1))[jss::engine_result]
                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        trustValidator(env, v.trustedMaster.reference);

        v.validated = env.app().getLedgerMaster().getValidatedLedger();
        if (BEAST_EXPECT(v.validated))
            BEAST_EXPECT(v.validated->exists(keylet::manifest(v.untrustedSigning.reference)));
        return v;
    }

    void
    testManifestLookupRestart(FeatureBitset features)
    {
        testcase("ManifestLookup with an empty cache finds a trusted signing key in the ledger");
        jtx::Env env{*this, manifestConfig(), features};
        auto const v = publishValidators(env);
        if (!v.validated)
            return;
        auto& jobQueue = env.app().getJobQueue();

        // The first look misses and adds the job that reads the ledger; the next look finds the
        // key.
        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        BEAST_EXPECT(!lookup.lookUp(v.trustedSigning.reference, v.validated));
        jobQueue.rendezvous();
        auto const form = lookup.lookUp(v.trustedSigning.reference, v.validated);
        if (!BEAST_EXPECT(form))
            return;
        BEAST_EXPECTS(
            form->size() == v.trustedSigning.keyForm.size(), std::to_string(form->size()));
        BEAST_EXPECT(*form == makeSlice(v.trustedSigning.keyForm));
        BEAST_EXPECTS(
            cache.getMasterKey(v.trustedSigning.reference) == v.trustedMaster.reference,
            strHex(cache.getMasterKey(v.trustedSigning.reference)));
    }

    void
    testManifestLookupUntrusted(FeatureBitset features)
    {
        testcase("ManifestLookup reads no copy and expands no key for an untrusted reference");
        jtx::Env env{*this, manifestConfig(), features};
        auto const v = publishValidators(env);
        if (!v.validated)
            return;
        auto& jobQueue = env.app().getJobQueue();

        ManifestCache cache;
        auto held =
            deserializeManifest(jtx::uovMasterManifest(v.trustedMaster, v.trustedSigning, 1));
        if (!BEAST_EXPECT(held))
            return;
        auto const disposition =
            cache.applyManifest(std::move(*held), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        auto const view = std::make_shared<ReadRecordingView const>(*v.validated);
        BEAST_EXPECT(!lookUp(env, lookup, v.untrustedSigning.reference, view, cache));
        BEAST_EXPECT(!view->wasRead(keylet::manifest(v.untrustedSigning.reference)));
        BEAST_EXPECT(!view->wasRead(keylet::manifest(v.untrustedMaster.first)));
        BEAST_EXPECT(view->wasRead(keylet::manifest(v.trustedMaster.reference)));
        BEAST_EXPECTS(
            cache.getMasterKey(v.untrustedSigning.reference) == v.untrustedSigning.reference,
            strHex(cache.getMasterKey(v.untrustedSigning.reference)));

        // A repeated miss in the same validated ledger reads nothing and adds no job.
        auto const again = std::make_shared<ReadRecordingView const>(*v.validated);
        BEAST_EXPECT(!lookup.lookUp(v.untrustedSigning.reference, again));
        jobQueue.rendezvous();
        BEAST_EXPECTS(again->readCount() == 0, std::to_string(again->readCount()));
    }

    void
    testManifestLookupCopyOfAnotherKey(FeatureBitset features)
    {
        testcase("ManifestLookup refuses a copy whose key form is not that of its master key");
        jtx::Env env{*this, manifestConfig(), features};
        auto const v = publishValidators(env);
        if (!v.validated)
            return;

        // The copy at the trusted reference names that reference in sfPublicKey. Its
        // sfMasterKeyForm, and every other field, are those of a validly signed manifest of
        // another key.
        auto const& other = jtx::uovKey(3);
        auto const& otherSigning = jtx::uovKey(4);
        auto const forged = jtx::manifestLedgerEntry(
            keylet::manifest(v.trustedMaster.reference),
            calcAccountID(v.trustedMaster.reference),
            jtx::uovMasterManifest(other, otherSigning, 2));
        forged->setFieldVL(sfPublicKey, v.trustedMaster.reference.slice());
        auto const view = std::make_shared<OpenView>(&*v.validated);
        view->rawReplace(forged);

        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        BEAST_EXPECT(!lookUp(env, lookup, otherSigning.reference, view, cache));
        BEAST_EXPECT(!lookUp(env, lookup, v.trustedSigning.reference, view, cache));
        BEAST_EXPECT(!cache.getSequence(other.reference));
        BEAST_EXPECTS(
            cache.getMasterKey(otherSigning.reference) == otherSigning.reference,
            strHex(cache.getMasterKey(otherSigning.reference)));

        // The loader of ledger manifests refuses the copy for every caller.
        ManifestCache cache2;
        auto const accepted =
            applyLedgerManifests(cache2, *view, {v.trustedMaster.reference}).accepted;
        BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        BEAST_EXPECT(!cache2.getSequence(other.reference));
    }

    void
    testManifestLookupRefusedOnce(FeatureBitset features)
    {
        testcase("ManifestLookup verifies once a trusted copy whose signature is bad");
        jtx::Env env{*this, manifestConfig(), features};
        auto const v = publishValidators(env);
        if (!v.validated)
            return;

        auto const entry = jtx::manifestLedgerEntry(
            keylet::manifest(v.trustedMaster.reference),
            calcAccountID(v.trustedMaster.reference),
            jtx::forgeMasterSignature(
                jtx::uovMasterManifest(v.trustedMaster, v.trustedSigning, 2)));
        OpenView forged{&*v.validated};
        forged.rawReplace(entry);

        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};

        // The check of the master signature expands the uov master key: 1.
        auto expansions = expansionCount(env);
        BEAST_EXPECT(!lookUp(
            env,
            lookup,
            v.trustedSigning.reference,
            std::make_shared<ReadRecordingView const>(forged),
            cache));
        BEAST_EXPECT(!cache.getSequence(v.trustedMaster.reference));
        BEAST_EXPECTS(
            expansionCount(env) - expansions == 1,
            std::to_string(expansionCount(env) - expansions));

        // The next validated ledger with the same copy reads it but does not verify it again.
        expansions = expansionCount(env);
        auto const next =
            std::make_shared<ReadRecordingView const>(forged, v.validated->header().seq + 1);
        BEAST_EXPECT(!lookUp(env, lookup, v.trustedSigning.reference, next, cache));
        BEAST_EXPECT(next->wasRead(keylet::manifest(v.trustedMaster.reference)));
        BEAST_EXPECTS(
            expansionCount(env) - expansions == 0,
            std::to_string(expansionCount(env) - expansions));

        // Another caller of the loader does not verify the refused copy again.
        auto const accepted =
            applyLedgerManifests(cache, forged, {v.trustedMaster.reference}).accepted;
        BEAST_EXPECTS(accepted == 0, std::to_string(accepted));
        BEAST_EXPECTS(
            expansionCount(env) - expansions == 0,
            std::to_string(expansionCount(env) - expansions));
    }

    void
    testManifestLookupRotation(FeatureBitset features)
    {
        testcase("ManifestLookup follows a rotation and a revocation on the ledger");
        jtx::Env env{*this, manifestConfig(), features};
        auto const& master = jtx::uovKey(0);
        auto const& first = jtx::uovKey(1);
        auto const& second = jtx::uovKey(2);
        jtx::fundMasterAccount(env, master.reference);
        trustValidator(env, master.reference);
        auto const& validators = env.app().getValidators();

        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        auto const keyForm = [&](jtx::UOVValidatorKey const& signing) {
            return lookUp(
                env,
                lookup,
                signing.reference,
                env.app().getLedgerMaster().getValidatedLedger(),
                cache);
        };

        {
            auto const result =
                jtx::submitManifest(
                    env, jtx::uovMasterManifest(master, first, 1))[jss::engine_result]
                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        BEAST_EXPECT(keyForm(first));

        {
            auto const result =
                jtx::submitManifest(
                    env, jtx::uovMasterManifest(master, second, 2))[jss::engine_result]
                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        BEAST_EXPECT(keyForm(second));
        BEAST_EXPECT(!keyForm(first));

        // The lookup reads the ledger only on a miss. A revocation reaches the server's cache when
        // the next round applies the trusted manifests of the ledger it builds on; trust in the
        // master key then ends, and no key form is found for its signing reference.
        {
            auto const result =
                jtx::submitManifest(env, jtx::uovMasterRevocation(master))[jss::engine_result]
                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        env.close();
        auto& manifests = env.app().getValidatorManifests();
        BEAST_EXPECT(manifests.revoked(master.reference));
        BEAST_EXPECT(!validators.trusted(master.reference));
        ManifestLookup serverLookup{manifests, validators, env.app().getJobQueue(), env.journal};
        BEAST_EXPECT(!lookUp(
            env,
            serverLookup,
            second.reference,
            env.app().getLedgerMaster().getValidatedLedger(),
            manifests));
    }

    void
    testManifestLookupGate(FeatureBitset features)
    {
        for (auto const feature : {featureOnChainManifests, featureQuantumUOV})
        {
            testcase << "ManifestLookup reads nothing without "
                     << (feature == featureQuantumUOV ? "QuantumUOV" : "OnChainManifests");
            jtx::Env env{*this, manifestConfig(), features - feature};
            auto const& master = jtx::uovKey(0);
            trustValidator(env, master.reference);
            env.close();
            auto const validated = env.app().getLedgerMaster().getValidatedLedger();
            if (!BEAST_EXPECT(validated))
                return;

            ManifestCache cache;
            ManifestLookup lookup{
                cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
            auto const view = std::make_shared<ReadRecordingView const>(*validated);
            BEAST_EXPECT(!lookUp(env, lookup, jtx::uovKey(1).reference, view, cache));
            BEAST_EXPECTS(view->readCount() == 0, std::to_string(view->readCount()));
        }
    }

    void
    testLookupNoValidatedLedger(FeatureBitset features)
    {
        testcase("ManifestLookup without a validated ledger finds no key");
        jtx::Env env{*this, features};
        auto& jobQueue = env.app().getJobQueue();

        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        BEAST_EXPECT(!lookup.lookUp(jtx::uovReferenceOfIndex(0), nullptr));
        jobQueue.rendezvous();
    }

    void
    testLookupOneJobPerLedger(FeatureBitset features)
    {
        testcase("ManifestLookup adds one job for a validated ledger");
        auto const& master = jtx::uovVectorKey(1);
        auto const& signing = jtx::uovVectorKey(0);
        jtx::Env env{*this, features};
        env.close();
        trustValidator(env, master.reference);
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto& jobQueue = env.app().getJobQueue();

        // The validated ledger with the manifest of the trusted master, as SetManifest stores it.
        OpenView stored{&*validated};
        stored.rawInsert(
            jtx::manifestLedgerEntry(
                keylet::manifest(master.reference),
                calcAccountID(master.reference),
                jtx::uovMasterManifest(master, signing, 1)));

        // The job of the first look waits in its read, so the second look comes while that job
        // is still added for the ledger.
        std::promise<void> release;
        auto const view = std::make_shared<ReadRecordingView const>(
            stored, std::nullopt, release.get_future().share());

        StreamSink sink{beast::Severity::Trace};
        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), beast::Journal{sink}};
        BEAST_EXPECT(!lookup.lookUp(signing.reference, view));
        BEAST_EXPECT(!lookup.lookUp(signing.reference, view));
        release.set_value();
        jobQueue.rendezvous();
        BEAST_EXPECTS(view->readCalls() == 1, std::to_string(view->readCalls()));

        auto const form = lookup.lookUp(signing.reference, view);
        if (!BEAST_EXPECT(form))
            return;
        BEAST_EXPECTS(form->size() == signing.keyForm.size(), std::to_string(form->size()));
        BEAST_EXPECT(*form == makeSlice(signing.keyForm));
        BEAST_EXPECTS(view->readCalls() == 1, std::to_string(view->readCalls()));
    }

    void
    testLookupQueueStopped(FeatureBitset features)
    {
        testcase("ManifestLookup with a stopped job queue reads nothing");
        jtx::Env env{*this, features};
        env.close();
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto& jobQueue = env.app().getJobQueue();
        jobQueue.stop();

        ManifestCache cache;
        ManifestLookup lookup{
            cache, env.app().getValidators(), env.app().getJobQueue(), env.journal};
        auto const view = std::make_shared<ReadRecordingView const>(*validated);
        auto const reference = jtx::uovReferenceOfIndex(0);
        // The queue takes no job, so each look tries to add one again.
        BEAST_EXPECT(!lookup.lookUp(reference, view));
        BEAST_EXPECT(!lookup.lookUp(reference, view));
        BEAST_EXPECTS(view->readCount() == 0, std::to_string(view->readCount()));
    }

    void
    testWithFeats(FeatureBitset features)
    {
        testManifestLookupRestart(features);
        testManifestLookupUntrusted(features);
        testManifestLookupCopyOfAnotherKey(features);
        testManifestLookupRefusedOnce(features);
        testManifestLookupRotation(features);
        testManifestLookupGate(features);
        testLookupNoValidatedLedger(features);
        testLookupOneJobPerLedger(features);
        testLookupQueueStopped(features);
    }

public:
    void
    run() override
    {
        auto const all = jtx::testableAmendments();
        testWithFeats(all);
    }
};

BEAST_DEFINE_TESTSUITE(ManifestLookup, overlay, xrpl);

}  // namespace xrpl::test
