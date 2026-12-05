
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Overlay.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/consensus/LedgerTrie.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class RCLValidations_test : public beast::unit_test::Suite
{
    void
    testChangeTrusted()
    {
        testcase("Change validation trusted status");
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const v = std::make_shared<STValidation>(
            xrpl::NetClock::time_point{},
            keys.first,
            keys.second,
            calcNodeID(keys.first),
            [&](STValidation& v) { v.setFieldU32(sfLedgerSequence, 123456); });

        BEAST_EXPECT(v->isTrusted());
        v->setUntrusted();
        BEAST_EXPECT(!v->isTrusted());

        RCLValidation rcv{v};
        BEAST_EXPECT(!rcv.trusted());
        rcv.setTrusted();
        BEAST_EXPECT(rcv.trusted());
        rcv.setUntrusted();
        BEAST_EXPECT(!rcv.trusted());
    }

    void
    testRCLValidatedLedger()
    {
        testcase("RCLValidatedLedger ancestry");

        using Seq = RCLValidatedLedger::Seq;
        using ID = RCLValidatedLedger::ID;

        // This tests RCLValidatedLedger properly implements the type
        // requirements of a LedgerTrie ledger, with its added behavior that
        // only the 256 prior ledger hashes are available to determine ancestry.
        Seq const maxAncestors = 256;

        //----------------------------------------------------------------------
        // Generate two ledger histories that agree on the first maxAncestors
        // ledgers, then diverge.

        std::vector<std::shared_ptr<Ledger const>> history;

        jtx::Env env(*this);
        Config const config;
        auto prev = std::make_shared<Ledger const>(
            kCreateGenesis,
            Rules{config.features},
            config.fees.toFees(),
            std::vector<UInt256>{},
            env.app().getNodeFamily());
        history.push_back(prev);
        for (auto i = 0; i < ((2 * maxAncestors) + 1); ++i)
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            next->updateSkipList();
            history.push_back(next);
            prev = next;
        }

        // altHistory agrees with first half of regular history
        Seq const diverge = history.size() / 2;
        std::vector<std::shared_ptr<Ledger const>> altHistory(
            history.begin(), history.begin() + diverge);
        // advance clock to get new ledgers
        using namespace std::chrono_literals;
        env.timeKeeper().set(env.timeKeeper().now() + 1200s);
        prev = altHistory.back();
        bool forceHash = true;
        while (altHistory.size() < history.size())
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            // Force a different hash on the first iteration
            next->updateSkipList();
            BEAST_EXPECT(next->read(keylet::feeSettings()));
            if (forceHash)
            {
                BEAST_EXPECT(next->setImmutable());
                forceHash = false;
            }

            altHistory.push_back(next);
            prev = next;
        }

        //----------------------------------------------------------------------

        // Empty ledger
        {
            RCLValidatedLedger const a{RCLValidatedLedger::MakeGenesis{}};
            BEAST_EXPECT(a.seq() == Seq{0});
            BEAST_EXPECT(a[Seq{0}] == ID{0});
            BEAST_EXPECT(a.minSeq() == Seq{0});
        }

        // Full history ledgers
        {
            std::shared_ptr<Ledger const> const ledger = history.back();
            RCLValidatedLedger const a{ledger, env.journal};
            BEAST_EXPECT(a.seq() == ledger->header().seq);
            BEAST_EXPECT(a.minSeq() == a.seq() - maxAncestors);
            // Ensure the ancestral 256 ledgers have proper ID
            for (Seq s = a.seq(); s > 0; s--)
            {
                if (s >= a.minSeq())
                {
                    BEAST_EXPECT(a[s] == history[s - 1]->header().hash);
                }
                else
                {
                    BEAST_EXPECT(a[s] == ID{0});
                }
            }
        }

        // Mismatch tests

        // Empty with non-empty
        {
            RCLValidatedLedger const a{RCLValidatedLedger::MakeGenesis{}};

            for (auto const& ledger : {history.back(), history[maxAncestors - 1]})
            {
                RCLValidatedLedger const b{ledger, env.journal};
                BEAST_EXPECT(mismatch(a, b) == 1);
                BEAST_EXPECT(mismatch(b, a) == 1);
            }
        }
        // Same chains, different seqs
        {
            RCLValidatedLedger const a{history.back(), env.journal};
            for (Seq s = a.seq(); s > 0; s--)
            {
                RCLValidatedLedger const b{history[s - 1], env.journal};
                if (s >= a.minSeq())
                {
                    BEAST_EXPECT(mismatch(a, b) == b.seq() + 1);
                    BEAST_EXPECT(mismatch(b, a) == b.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(mismatch(a, b) == Seq{1});
                    BEAST_EXPECT(mismatch(b, a) == Seq{1});
                }
            }
        }
        // Different chains, same seqs
        {
            // Alt history diverged at history.size()/2
            for (Seq s = 1; s < history.size(); ++s)
            {
                RCLValidatedLedger const a{history[s - 1], env.journal};
                RCLValidatedLedger const b{altHistory[s - 1], env.journal};

                BEAST_EXPECT(a.seq() == b.seq());
                if (s <= diverge)
                {
                    BEAST_EXPECT(a[a.seq()] == b[b.seq()]);
                    BEAST_EXPECT(mismatch(a, b) == a.seq() + 1);
                    BEAST_EXPECT(mismatch(b, a) == a.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(a[a.seq()] != b[b.seq()]);
                    BEAST_EXPECT(mismatch(a, b) == diverge + 1);
                    BEAST_EXPECT(mismatch(b, a) == diverge + 1);
                }
            }
        }
        // Different chains, different seqs
        {
            // Compare around the divergence point
            RCLValidatedLedger const a{history[diverge], env.journal};
            for (Seq offset = diverge / 2; offset < 3 * diverge / 2; ++offset)
            {
                RCLValidatedLedger const b{altHistory[offset - 1], env.journal};
                if (offset <= diverge)
                {
                    BEAST_EXPECT(mismatch(a, b) == b.seq() + 1);
                }
                else
                {
                    BEAST_EXPECT(mismatch(a, b) == diverge + 1);
                }
            }
        }
    }

    void
    testLedgerTrieRCLValidatedLedger()
    {
        testcase("RCLValidatedLedger LedgerTrie");

        // This test exposes an issue with the limited 256
        // ancestor hash design of RCLValidatedLedger.
        // There is only a single chain of validated ledgers
        // but the 256 gap causes a "split" in the LedgerTrie
        // due to the lack of ancestry information for a later ledger.
        // This exposes a bug in which we are unable to remove
        // support for a ledger hash which is already in the trie.

        using Seq = RCLValidatedLedger::Seq;

        // Max known ancestors for each ledger
        Seq const maxAncestors = 256;
        std::vector<std::shared_ptr<Ledger const>> history;

        // Generate a chain of 256 + 10 ledgers
        jtx::Env env(*this);
        auto& j = env.journal;
        Config const config;
        auto prev = std::make_shared<Ledger const>(
            kCreateGenesis,
            Rules{config.features},
            config.fees.toFees(),
            std::vector<UInt256>{},
            env.app().getNodeFamily());
        history.push_back(prev);
        for (auto i = 0; i < (maxAncestors + 10); ++i)
        {
            auto const next =
                std::make_shared<Ledger>(*prev, env.app().getTimeKeeper().closeTime());
            next->updateSkipList();
            history.push_back(next);
            prev = next;
        }

        LedgerTrie<RCLValidatedLedger> trie;

        // First, create the single branch trie, with ledgers
        // separated by exactly 256 ledgers
        auto const ledg002 = RCLValidatedLedger{history[1], j};
        auto const ledg258 = RCLValidatedLedger{history[257], j};
        auto const ledg259 = RCLValidatedLedger{history[258], j};

        trie.insert(ledg002);
        trie.insert(ledg258, 4);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                     |-AB868A..36C8[1,3)(T:1,B:5)
        //                                                 |-AB868A..37C8[3,259)(T:4,B:4)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 5);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 4);
        BEAST_EXPECT(trie.branchSupport(ledg258) == 4);

        // Move three of the s258 ledgers to s259, which splits the trie
        // due to the 256 ancestry limit
        BEAST_EXPECT(trie.remove(ledg258, 3));
        trie.insert(ledg259, 3);
        [[maybe_unused]] auto const unused1 = trie.getPreferred(1);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                     |-AB868A..37C9[1,260)(T:3,B:3)
        //                     |-AB868A..36C8[1,3)(T:1,B:2)
        //                                                 |-AB868A..37C8[3,259)(T:1,B:1)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 2);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg258) == 1);
        BEAST_EXPECT(trie.tipSupport(ledg259) == 3);
        BEAST_EXPECT(trie.branchSupport(ledg259) == 3);

        // The last call to trie.getPreferred cycled the children of the root
        // node to make the new branch the first child (since it has support 3)
        // then verify the remove call works
        // past bug: remove had assumed the first child of a node in the trie
        //      which matches is the *only* child in the trie which matches.
        //      This is **NOT** true with the limited 256 ledger ancestry
        //      quirk of RCLValidation and prevents deleting the old support
        //      for ledger 257

        BEAST_EXPECT(trie.remove(RCLValidatedLedger{history[257], env.journal}, 1));
        trie.insert(RCLValidatedLedger{history[258], env.journal}, 1);
        [[maybe_unused]] auto const unused2 = trie.getPreferred(1);
        // trie.dump(std::cout);
        // 000000[0,1)(T:0,B:5)
        //                      |-AB868A..37C9[1,260)(T:4,B:4)
        //                      |-AB868A..36C8[1,3)(T:1,B:1)
        BEAST_EXPECT(trie.tipSupport(ledg002) == 1);
        BEAST_EXPECT(trie.branchSupport(ledg002) == 1);
        BEAST_EXPECT(trie.tipSupport(ledg258) == 0);
        // 258 no longer lives on a tip in the tree, BUT it is an ancestor
        // of 259 which is a tip and therefore gets it's branchSupport value
        // implicitly
        BEAST_EXPECT(trie.branchSupport(ledg258) == 4);
        BEAST_EXPECT(trie.tipSupport(ledg259) == 4);
        BEAST_EXPECT(trie.branchSupport(ledg259) == 4);
    }

    // The keys of a validator: the key that signs its validations, the seed
    // or secret key of that key, and its master key.
    struct Signer
    {
        PublicKey signing;
        SecretKey secret;
        PublicKey master;
    };

    // The uov key of a 32 byte seed given as hex.
    static jtx::UOVValidatorKey
    uovKey(std::string_view seedHex)
    {
        auto const seed = strUnHex(seedHex);
        if (!seed)
            Throw<std::runtime_error>("uovKey: the seed is not hex");
        return jtx::uovValidatorKey(SecretKey{makeSlice(*seed)});
    }

    // Trust the validators of `masterKeys`, with no ledger close.
    static void
    trustValidators(jtx::Env& env, std::vector<PublicKey> const& masterKeys)
    {
        std::vector<std::string> configKeys;
        configKeys.reserve(masterKeys.size());
        for (auto const& key : masterKeys)
            configKeys.push_back(toNodePublicText(key));
        auto& validators = env.app().getValidators();
        if (!validators.load(std::nullopt, configKeys, {}))
            Throw<std::runtime_error>("trustValidators: a validator key does not load");
        std::ignore = validators.updateTrusted(
            {},
            env.timeKeeper().now(),
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter(),
            true);
    }

    // A full validation of ledger `hash` at `seq` by `signer`, marked
    // untrusted as one from a peer is.
    static std::shared_ptr<STValidation>
    makeValidation(
        Signer const& signer,
        NetClock::time_point signTime,
        std::uint32_t seq,
        uint256 const& hash,
        std::uint64_t cookie = 0)
    {
        auto val = std::make_shared<STValidation>(
            signTime,
            signer.signing,
            signer.secret,
            calcNodeID(signer.master),
            [&](STValidation& v) {
                v.setFieldU32(sfLedgerSequence, seq);
                v.setFieldH256(sfLedgerHash, hash);
                v.setFlag(kVfFullValidation);
                if (cookie != 0)
                    v.setFieldU64(sfCookie, cookie);
            });
        val->setUntrusted();
        return val;
    }

    void
    testHandleNewValidationOutcomes()
    {
        testcase("Outcomes of handleNewValidation");
        using namespace jtx;

        // Every log level is on, so that each log statement on these paths
        // runs. The text is not checked.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::All};

        // The validations below are for sequences 3 and 4. The validated
        // ledger is past them, so the server asks for no ledger to accept.
        for (int i = 0; i < 4; ++i)
            env.close();

        // A validator with a uov master key and a uov signing key.
        auto const master =
            uovKey("FFFEFDFCFBFAF9F8F7F6F5F4F3F2F1F0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1E0");
        auto const signing =
            uovKey("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F");
        auto manifest = deserializeManifest(
            uovMasterManifest(master, signing, 1), EnabledAlgorithms::compiled());
        if (!BEAST_EXPECT(manifest))
            return;
        BEAST_EXPECT(
            env.app().getValidatorManifests().applyManifest(
                std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);
        Signer const uovSigner{
            .signing = signing.reference, .secret = signing.seed, .master = master.reference};

        // A validator whose one secp256k1 key has no manifest.
        auto const [secpKey, secpSecret] = randomKeyPair(KeyType::Secp256k1);
        Signer const secpSigner{.signing = secpKey, .secret = secpSecret, .master = secpKey};

        // A uov validator that no list has.
        auto const unlisted =
            uovKey("5A0F3C96E1278B44D2196EA370BD08C531F49A572CE863B00D864FDA157BC922");
        Signer const unlistedSigner{
            .signing = unlisted.reference, .secret = unlisted.seed, .master = unlisted.reference};

        trustValidators(env, {master.reference, secpKey});

        auto& validations = env.app().getValidations();
        auto const signTime = env.app().getTimeKeeper().closeTime();
        auto const expectTrusted = [&](uint256 const& hash, std::size_t count) {
            auto const actual = validations.numTrustedForLedger(hash);
            BEAST_EXPECTS(actual == count, to_string(hash) + ": " + std::to_string(actual));
        };

        // The first validation of a trusted validator counts for its ledger.
        handleNewValidation(env.app(), makeValidation(uovSigner, signTime, 3, uint256{3}), "test");
        expectTrusted(uint256{3}, 1);

        // A second one at the same sequence for another ledger conflicts.
        handleNewValidation(env.app(), makeValidation(uovSigner, signTime, 3, uint256{4}), "test");
        expectTrusted(uint256{4}, 0);
        expectTrusted(uint256{3}, 1);

        // A second one for the same ledger with another cookie is a
        // multiple.
        handleNewValidation(
            env.app(), makeValidation(uovSigner, signTime, 3, uint256{3}, 2), "test");
        expectTrusted(uint256{3}, 1);

        // A later validation at the next sequence counts. The caller asks
        // for no check to accept the ledger.
        using namespace std::chrono_literals;
        handleNewValidation(
            env.app(),
            makeValidation(uovSigner, signTime + 1s, 4, uint256{5}),
            "test",
            BypassAccept::Yes,
            env.journal);
        expectTrusted(uint256{5}, 1);

        // A conflict from a trusted validator that has no manifest.
        handleNewValidation(env.app(), makeValidation(secpSigner, signTime, 3, uint256{6}), "test");
        expectTrusted(uint256{6}, 1);
        handleNewValidation(env.app(), makeValidation(secpSigner, signTime, 3, uint256{7}), "test");
        expectTrusted(uint256{7}, 0);

        // A conflict from a validator that is not listed: neither counts.
        handleNewValidation(
            env.app(), makeValidation(unlistedSigner, signTime, 3, uint256{8}), "test");
        expectTrusted(uint256{8}, 0);
        handleNewValidation(
            env.app(), makeValidation(unlistedSigner, signTime, 3, uint256{9}), "test");
        expectTrusted(uint256{9}, 0);

        env.app().getJobQueue().rendezvous();
    }

    void
    testRecvValidationRelay()
    {
        testcase("recvValidation says whether to relay");
        using namespace jtx;

        auto const [key, secret] = randomKeyPair(KeyType::Secp256k1);
        Signer const signer{.signing = key, .secret = secret, .master = key};

        // The validations are for sequence 3. The validated ledger is past
        // it, so the server asks for no ledger to accept.
        auto const closeLedgers = [](Env& env) {
            for (int i = 0; i < 4; ++i)
                env.close();
        };

        {
            // The default configuration relays an untrusted validation.
            Env env{*this};
            closeLedgers(env);
            auto const val =
                makeValidation(signer, env.app().getTimeKeeper().closeTime(), 3, uint256{3});
            BEAST_EXPECT(env.app().getOPs().recvValidation(val, "test"));
            BEAST_EXPECT(!val->isTrusted());
            env.app().getJobQueue().rendezvous();
        }
        {
            // Configured not to relay untrusted validations.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->relayUntrustedValidations = 0;
                        return cfg;
                    })};
            closeLedgers(env);
            auto const signTime = env.app().getTimeKeeper().closeTime();

            auto const untrusted = makeValidation(signer, signTime, 3, uint256{3});
            BEAST_EXPECT(!env.app().getOPs().recvValidation(untrusted, "test"));
            BEAST_EXPECT(!untrusted->isTrusted());

            // The validation of a trusted validator is relayed all the same.
            auto const [trustedKey, trustedSecret] = randomKeyPair(KeyType::Secp256k1);
            Signer const trustedSigner{
                .signing = trustedKey, .secret = trustedSecret, .master = trustedKey};
            trustValidators(env, {trustedKey});
            auto const trusted = makeValidation(trustedSigner, signTime, 3, uint256{3});
            BEAST_EXPECT(env.app().getOPs().recvValidation(trusted, "test"));
            BEAST_EXPECT(trusted->isTrusted());
            env.app().getJobQueue().rendezvous();
        }
    }

public:
    void
    run() override
    {
        testChangeTrusted();
        testRCLValidatedLedger();
        testLedgerTrieRCLValidatedLedger();
        testHandleNewValidationOutcomes();
        testRecvValidationRelay();
    }
};

BEAST_DEFINE_TESTSUITE(RCLValidations, app, xrpl);

}  // namespace xrpl::test
