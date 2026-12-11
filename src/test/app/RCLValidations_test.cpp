
#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Overlay.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/consensus/LedgerTrie.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/AmendmentTable.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <cstddef>
#include <cstdint>
#include <limits>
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
    testLocalValidationNotOnUNL()
    {
        testcase("Local validation from a validator not on its UNL");

        using namespace test::jtx;

        // A validator whose own key is not in [validators] still trusts its
        // own key, so its validations stay trusted in handleNewValidation.
        auto const seed = randomSeed();
        auto cfg = validator(envconfig(), toBase58(seed));
        cfg->section(Sections::kValidators)
            .append(toBase58(TokenType::NodePublic, randomKeyPair(KeyType::Secp256k1).first));
        Env env{*this, std::move(cfg)};
        env.close();

        auto const sk = generateSecretKey(KeyType::Secp256k1, seed);
        auto const pk = derivePublicKey(KeyType::Secp256k1, sk);
        BEAST_EXPECT(env.app().getValidationPublicKey() == pk);
        BEAST_EXPECT(env.app().getValidators().getTrustedKey(pk) == pk);

        auto const validation = std::make_shared<STValidation>(
            env.app().getTimeKeeper().closeTime(),
            pk,
            sk,
            calcNodeID(pk),
            [&](STValidation& stValidation) {
                stValidation.setFieldU32(sfLedgerSequence, env.closed()->seq());
                stValidation.setFieldH256(sfLedgerHash, env.closed()->header().hash);
            });
        BEAST_EXPECT(validation->isTrusted());

        handleNewValidation(env.app(), validation, "local", env.journal);
        BEAST_EXPECT(validation->isTrusted());
        BEAST_EXPECT(validating(env));
    }

    using KeyPair = std::pair<PublicKey, SecretKey>;

    static std::string
    serialize(STObject const& st)
    {
        Serializer serializer;
        st.add(serializer);
        return std::string(static_cast<char const*>(serializer.data()), serializer.size());
    }

    static std::string
    makeManifest(KeyPair const& master, KeyPair const& signing, std::uint32_t seq)
    {
        STObject st(sfGeneric);
        st[sfSequence] = seq;
        st[sfPublicKey] = master.first;
        st[sfSigningPubKey] = signing.first;
        sign(st, HashPrefix::Manifest, KeyType::Secp256k1, signing.second);
        sign(st, HashPrefix::Manifest, KeyType::Ed25519, master.second, sfMasterSignature);
        return serialize(st);
    }

    static std::string
    makeRevocation(KeyPair const& master)
    {
        STObject st(sfGeneric);
        st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
        st[sfPublicKey] = master.first;
        sign(st, HashPrefix::Manifest, KeyType::Ed25519, master.second, sfMasterSignature);
        return serialize(st);
    }

    // A validator running with `signing` under manifest 1 of `master`.
    std::unique_ptr<test::jtx::Env>
    tokenValidator(KeyPair const& master, KeyPair const& signing)
    {
        json::Value token(json::ValueType::Object);
        token["manifest"] = base64Encode(makeManifest(master, signing, 1));
        token["validation_secret_key"] =
            strHex(Slice{signing.second.data(), signing.second.size()});
        auto cfg = test::jtx::envconfig();
        cfg->section(Sections::kValidatorToken).append(base64Encode(to_string(token)));
        auto env = std::make_unique<test::jtx::Env>(*this, std::move(cfg));
        env->close();
        return env;
    }

    static ManifestDisposition
    applyManifest(test::jtx::Env& env, std::string const& serialized)
    {
        auto manifest = deserializeManifest(serialized);
        if (!manifest)
            return ManifestDisposition::Invalid;
        return env.app().getValidatorManifests().applyManifest(
            std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
    }

    static bool
    validating(test::jtx::Env& env)
    {
        return env.rpc("consensus_info")[jss::result][jss::info]["validating"].asBool();
    }

    void
    testOwnKeyRotated()
    {
        testcase("Validator whose own signing key is rotated");

        // Manifest 2 for the validator's master key reaches it while it still
        // runs with the signing key of manifest 1.
        auto const master = randomKeyPair(KeyType::Ed25519);
        auto const oldKey = randomKeyPair(KeyType::Secp256k1);
        auto const env = tokenValidator(master, oldKey);
        BEAST_EXPECT(env->app().getValidators().getTrustedKey(oldKey.first) == master.first);
        BEAST_EXPECT(validating(*env));

        // A manifest no newer than the validator's current one changes nothing.
        BEAST_EXPECT(
            applyManifest(*env, makeManifest(master, randomKeyPair(KeyType::Secp256k1), 1)) ==
            ManifestDisposition::Stale);
        env->close();
        BEAST_EXPECT(validating(*env));

        BEAST_EXPECT(
            applyManifest(*env, makeManifest(master, randomKeyPair(KeyType::Secp256k1), 2)) ==
            ManifestDisposition::Accepted);
        BEAST_EXPECT(!env->app().getValidators().getTrustedKey(oldKey.first));

        // A validation from the round already under way is untrusted, as peers
        // that applied manifest 2 treat it.
        auto const validation = std::make_shared<STValidation>(
            env->app().getTimeKeeper().closeTime(),
            oldKey.first,
            oldKey.second,
            calcNodeID(master.first),
            [&](STValidation& stValidation) {
                stValidation.setFieldU32(sfLedgerSequence, env->closed()->seq());
                stValidation.setFieldH256(sfLedgerHash, env->closed()->header().hash);
            });
        handleNewValidation(env->app(), validation, "local", env->journal);
        BEAST_EXPECT(!validation->isTrusted());

        env->close();
        BEAST_EXPECT(!validating(*env));
    }

    void
    testOwnKeyRevoked()
    {
        testcase("Validator whose own master key is revoked");

        auto const master = randomKeyPair(KeyType::Ed25519);
        auto const env = tokenValidator(master, randomKeyPair(KeyType::Secp256k1));
        BEAST_EXPECT(validating(*env));

        BEAST_EXPECT(applyManifest(*env, makeRevocation(master)) == ManifestDisposition::Accepted);
        env->close();
        BEAST_EXPECT(!validating(*env));
    }

    // The tier of `master` in the manifest cache; empty if the key is not
    // cached or is not tracked as untrusted.
    static std::optional<UntrustedTier>
    untrustedTier(test::jtx::Env& env, PublicKey const& master)
    {
        std::optional<UntrustedTier> result;
        env.app().getValidatorManifests().forEachManifest(
            [](std::size_t) {},
            [&](Manifest const& manifest, std::optional<UntrustedTier> tier) {
                if (manifest.masterKey == master)
                    result = tier;
            });
        return result;
    }

    void
    testUnlistedValidationNotesKeyUse()
    {
        testcase("Validation from an unlisted validator notes key use");

        using namespace test::jtx;

        Env env{*this};
        env.close();

        auto& manifests = env.app().getValidatorManifests();

        // A validation as it arrives from a peer: untrusted until
        // handleNewValidation finds its signer on the UNL.
        auto const validate = [&](KeyPair const& master, KeyPair const& signing) {
            auto const validation = std::make_shared<STValidation>(
                env.app().getTimeKeeper().closeTime(),
                signing.first,
                signing.second,
                calcNodeID(master.first),
                [&](STValidation& stValidation) {
                    stValidation.setFieldU32(sfLedgerSequence, env.closed()->seq());
                    stValidation.setFieldH256(sfLedgerHash, env.closed()->header().hash);
                });
            validation->setUntrusted();
            auto const status = handleNewValidation(env.app(), validation, "peer", env.journal);
            BEAST_EXPECT(!status);
            BEAST_EXPECT(!validation->isTrusted());
        };

        auto const gossip = [&](KeyPair const& master, KeyPair const& signing) {
            auto manifest = deserializeManifest(makeManifest(master, signing, 1));
            BEAST_EXPECT(manifest.has_value());
            return manifests.applyManifest(
                std::move(*manifest),  // NOLINT(bugprone-unchecked-optional-access)
                ManifestRateLimitCapPolicy::Capped);
        };

        // An unlisted key's manifest received from a peer waits in probation.
        // The key's first validation promotes it.
        auto const master = randomKeyPair(KeyType::Ed25519);
        auto const signing = randomKeyPair(KeyType::Secp256k1);
        BEAST_EXPECT(gossip(master, signing) == ManifestDisposition::AcceptedProbation);
        BEAST_EXPECT(untrustedTier(env, master.first) == UntrustedTier::Probation);

        validate(master, signing);
        BEAST_EXPECT(untrustedTier(env, master.first) == UntrustedTier::Live);

        // A key that does not validate stays in probation.
        auto const idleMaster = randomKeyPair(KeyType::Ed25519);
        BEAST_EXPECT(
            gossip(idleMaster, randomKeyPair(KeyType::Secp256k1)) ==
            ManifestDisposition::AcceptedProbation);
        BEAST_EXPECT(untrustedTier(env, idleMaster.first) == UntrustedTier::Probation);

        // A validation seen before the signer's manifest is remembered, so
        // the manifest is admitted live when it arrives.
        auto const lateMaster = randomKeyPair(KeyType::Ed25519);
        auto const lateSigning = randomKeyPair(KeyType::Secp256k1);
        validate(lateMaster, lateSigning);
        BEAST_EXPECT(gossip(lateMaster, lateSigning) == ManifestDisposition::Accepted);
        BEAST_EXPECT(untrustedTier(env, lateMaster.first) == UntrustedTier::Live);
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

    // A full validation of ledger `hash` with sequence `seq`, signed by
    // `signer` at `signTime`, as a peer sends it. `cookie` is the cookie of
    // the server that signed it.
    static std::shared_ptr<STValidation>
    peerValidation(
        jtx::Account const& signer,
        NetClock::time_point signTime,
        UInt256 const& hash,
        std::uint32_t seq,
        std::optional<std::uint64_t> cookie = std::nullopt)
    {
        auto val = std::make_shared<STValidation>(
            signTime, signer.pk(), signer.sk(), calcNodeID(signer.pk()), [&](STValidation& v) {
                v.setFieldH256(sfLedgerHash, hash);
                v.setFieldU32(sfLedgerSequence, seq);
                if (cookie)
                    v.setFieldU64(sfCookie, *cookie);
                v.setFlag(kVfFullValidation);
            });
        // The constructor trusts the validation, and a validation from a
        // peer is not trusted until the handler finds its key trusted.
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
        auto manifest = deserializeManifest(uovMasterManifest(master, signing, 1));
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
        handleNewValidation(
            env.app(), makeValidation(uovSigner, signTime, 3, uint256{3}), "test", env.journal);
        expectTrusted(uint256{3}, 1);

        // A second one at the same sequence for another ledger conflicts.
        handleNewValidation(
            env.app(), makeValidation(uovSigner, signTime, 3, uint256{4}), "test", env.journal);
        expectTrusted(uint256{4}, 0);
        expectTrusted(uint256{3}, 1);

        // A second one for the same ledger with another cookie is a
        // multiple.
        handleNewValidation(
            env.app(), makeValidation(uovSigner, signTime, 3, uint256{3}, 2), "test", env.journal);
        expectTrusted(uint256{3}, 1);

        // A later validation at the next sequence counts. The caller asks
        // for no check to accept the ledger.
        using namespace std::chrono_literals;
        handleNewValidation(
            env.app(),
            makeValidation(uovSigner, signTime + 1s, 4, uint256{5}),
            "test",
            env.journal,
            BypassAccept::Yes);
        expectTrusted(uint256{5}, 1);

        // A conflict from a trusted validator that has no manifest.
        handleNewValidation(
            env.app(), makeValidation(secpSigner, signTime, 3, uint256{6}), "test", env.journal);
        expectTrusted(uint256{6}, 1);
        handleNewValidation(
            env.app(), makeValidation(secpSigner, signTime, 3, uint256{7}), "test", env.journal);
        expectTrusted(uint256{7}, 0);

        // A conflict from a validator that is not listed: neither counts.
        handleNewValidation(
            env.app(),
            makeValidation(unlistedSigner, signTime, 3, uint256{8}),
            "test",
            env.journal);
        expectTrusted(uint256{8}, 0);
        handleNewValidation(
            env.app(),
            makeValidation(unlistedSigner, signTime, 3, uint256{9}),
            "test",
            env.journal);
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

    void
    testByzantineLogOfUntrusted()
    {
        using namespace jtx;

        // A validator that no list has sends two validations of one ledger
        // that differ in the cookie. The server records no validation of a
        // validator that no list has, so it logs neither of them.
        auto const [key, secret] = randomKeyPair(KeyType::Secp256k1);
        Signer const signer{.signing = key, .secret = secret, .master = key};
        auto const line = "Byzantine Behavior Detector: untrusted " + toNodePublicText(key) +
            ": Multiple validations for 3/";

        for (auto const threshold : {beast::Severity::Info, beast::Severity::Error})
        {
            testcase << "Two validations of a validator that no list has with logs at "
                     << (threshold == beast::Severity::Info ? "Info" : "Error");

            // The log goes to a string, which has it when the server is gone.
            std::string logs;
            {
                Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), threshold};

                // The validations are for sequence 3. The validated ledger
                // is past it, so the server asks for no ledger to accept.
                for (int i = 0; i < 4; ++i)
                    env.close();

                auto const signTime = env.app().getTimeKeeper().closeTime();
                handleNewValidation(
                    env.app(),
                    makeValidation(signer, signTime, 3, uint256{3}),
                    "test",
                    env.journal);
                handleNewValidation(
                    env.app(),
                    makeValidation(signer, signTime, 3, uint256{3}, 2),
                    "test",
                    env.journal);
                BEAST_EXPECT(env.app().getValidations().numTrustedForLedger(uint256{3}) == 0);
                env.app().getJobQueue().rendezvous();
            }
            BEAST_EXPECTS(!logs.contains(line), logs);
        }
    }

    void
    testVotingLedgerAmendments()
    {
        testcase("The validation of a voting ledger names the amendments to vote for");
        using namespace jtx;

        // Whether the validation that a validator signs for ledger 255, the
        // ledger before a flag ledger, has Amendments. With `veto` the
        // validator votes for no amendment.
        auto const votes = [this](bool veto) {
            Env env{*this, validator(envconfig(), "")};
            auto& table = env.app().getAmendmentTable();
            if (veto)
            {
                for (auto const& amendment : table.getDesired())
                    table.veto(amendment);
            }
            BEAST_EXPECT(table.getDesired().empty() == veto);

            while (env.closed()->header().seq < 255)
                env.close();
            auto const closed = env.closed();
            auto const validations = env.app().getValidations().getTrustedForLedger(
                closed->header().hash, closed->header().seq);
            if (!BEAST_EXPECTS(validations.size() == 1, std::to_string(validations.size())))
                return !veto;
            // The server version is in the validation of a voting ledger only.
            BEAST_EXPECT(validations.front()->isFieldPresent(sfServerVersion));
            return validations.front()->isFieldPresent(sfAmendments);
        };

        BEAST_EXPECT(votes(false));
        BEAST_EXPECT(!votes(true));
    }

    // The number of times that `text` is in `logs`.
    static std::size_t
    count(std::string const& logs, std::string const& text)
    {
        std::size_t found = 0;
        for (auto at = logs.find(text); at != std::string::npos;
             at = logs.find(text, at + text.size()))
            ++found;
        return found;
    }

    void
    testHandleNewValidationTrusted()
    {
        testcase("handleNewValidation reports the faults of a trusted validator");
        using namespace jtx;
        using namespace std::chrono_literals;

        // A validation is signed with a secp256k1 key only.
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Secp256k1};
        Account const plain{"plain", KeyType::Secp256k1};
        Account const stranger{"stranger", KeyType::Secp256k1};
        auto const keyText = [](Account const& account) {
            return toBase58(TokenType::NodePublic, account.pk());
        };

        std::string logs;
        std::string seqText;
        std::string hashText;
        {
            // The log is captured at error severity, which is the severity of
            // a report about a trusted validator.
            Env env{
                *this,
                envconfig(),
                testableAmendments(),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Error};

            // The server trusts `master`, which signs with `ephemeral`, and
            // `plain`, which signs with its master key. The keys are in the
            // trusted set after the round of the close.
            BEAST_EXPECT(env.app().getValidators().load(
                std::nullopt, {keyText(master), keyText(plain)}, {}));
            auto manifest = deserializeManifest(jtx::makeManifest(master, ephemeral, 1));
            if (BEAST_EXPECT(manifest); !manifest.has_value())
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                std::move(*manifest), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
            env.close();

            auto const now = env.timeKeeper().now();
            auto const hash = env.closed()->header().hash;
            auto const seq = env.closed()->header().seq;
            UInt256 const otherHash{1};
            seqText = std::to_string(seq);
            hashText = to_string(hash);
            auto& validations = env.app().getValidations();

            // A current validation of a trusted validator is kept. With
            // BypassAccept::Yes the handler logs that it does not check the
            // ledger for acceptance.
            {
                test::StreamSink sink{beast::Severity::Trace};
                handleNewValidation(
                    env.app(),
                    peerValidation(ephemeral, now, hash, seq),
                    "test",
                    beast::Journal{sink},
                    BypassAccept::Yes);
                auto const trusted = validations.numTrustedForLedger(hash);
                BEAST_EXPECTS(trusted == 1, std::to_string(trusted));
                auto const text = sink.messages().str();
                BEAST_EXPECTS(
                    text == "Bypassing checkAccept for validation " + hashText + "\n", text);
            }

            // Another ledger with the same sequence.
            handleNewValidation(
                env.app(), peerValidation(ephemeral, now, otherHash, seq), "test", env.journal);

            // The same ledger from a server with another cookie.
            handleNewValidation(
                env.app(), peerValidation(ephemeral, now, hash, seq, 7), "test", env.journal);

            // A validation that was signed one hour ago is stale, and the
            // handler reports no fault for it.
            handleNewValidation(
                env.app(),
                peerValidation(ephemeral, now - 1h, otherHash, seq + 1),
                "test",
                env.journal);

            // A trusted validator that signs with its master key.
            handleNewValidation(
                env.app(), peerValidation(plain, now, hash, seq), "test", env.journal);
            handleNewValidation(
                env.app(), peerValidation(plain, now, otherHash, seq), "test", env.journal);
            {
                auto const trusted = validations.numTrustedForLedger(hash);
                BEAST_EXPECTS(trusted == 2, std::to_string(trusted));
            }

            // The handler does not keep a validation of a validator that is
            // not listed, so it reports no fault for one.
            handleNewValidation(
                env.app(), peerValidation(stranger, now, hash, seq), "test", env.journal);
            handleNewValidation(
                env.app(), peerValidation(stranger, now, otherHash, seq), "test", env.journal);
        }

        std::string const detector{"Byzantine Behavior Detector: "};
        auto const signedByEphemeral =
            detector + "trusted " + keyText(ephemeral) + ":" + keyText(master) + ": ";
        BEAST_EXPECTS(
            count(logs, signedByEphemeral + "Conflicting validation for " + seqText + "!") == 1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                signedByEphemeral + "Multiple validations for " + seqText + "/" + hashText + "!") ==
                1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                detector + "trusted " + keyText(plain) + ": Conflicting validation for " + seqText +
                    "!") == 1,
            logs);
        BEAST_EXPECTS(count(logs, detector) == 3, logs);
    }

    void
    testHandleNewValidationUntrusted()
    {
        testcase("handleNewValidation reports the faults of a validator that is not trusted");
        using namespace jtx;

        Account const stranger{"stranger", KeyType::Secp256k1};
        auto const key = toBase58(TokenType::NodePublic, stranger.pk());

        std::string logs;
        std::string seqText;
        std::string hashText;
        {
            // The log is captured at info severity, which is the severity of
            // a report about a validator that is not trusted.
            Env env{
                *this,
                envconfig(),
                testableAmendments(),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Info};
            env.close();

            // The server lists `stranger` and does not trust it, because no
            // round starts after the load. The handler does not keep a
            // validation of a validator that is not listed.
            BEAST_EXPECT(env.app().getValidators().load(std::nullopt, {key}, {}));

            auto const now = env.timeKeeper().now();
            auto const hash = env.closed()->header().hash;
            auto const seq = env.closed()->header().seq;
            seqText = std::to_string(seq);
            hashText = to_string(hash);

            handleNewValidation(
                env.app(), peerValidation(stranger, now, hash, seq), "test", env.journal);
            auto const trusted = env.app().getValidations().numTrustedForLedger(hash);
            BEAST_EXPECTS(trusted == 0, std::to_string(trusted));

            // Another ledger with the same sequence.
            handleNewValidation(
                env.app(), peerValidation(stranger, now, UInt256{1}, seq), "test", env.journal);

            // The same ledger from a server with another cookie.
            handleNewValidation(
                env.app(), peerValidation(stranger, now, hash, seq, 7), "test", env.journal);
        }

        std::string const detector{"Byzantine Behavior Detector: "};
        BEAST_EXPECTS(
            count(
                logs,
                detector + "untrusted " + key + ": Conflicting validation for " + seqText + "!") ==
                1,
            logs);
        BEAST_EXPECTS(
            count(
                logs,
                detector + "untrusted " + key + ": Multiple validations for " + seqText + "/" +
                    hashText + "!") == 1,
            logs);
        BEAST_EXPECTS(count(logs, detector) == 2, logs);
    }

public:
    void
    run() override
    {
        testChangeTrusted();
        testLocalValidationNotOnUNL();
        testOwnKeyRotated();
        testOwnKeyRevoked();
        testUnlistedValidationNotesKeyUse();
        testRCLValidatedLedger();
        testLedgerTrieRCLValidatedLedger();
        testHandleNewValidationOutcomes();
        testRecvValidationRelay();
        testByzantineLogOfUntrusted();
        testVotingLedgerAmendments();
        testHandleNewValidationTrusted();
        testHandleNewValidationUntrusted();
    }
};

BEAST_DEFINE_TESTSUITE(RCLValidations, app, xrpl);

}  // namespace xrpl::test
