#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/PeerImp.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/Wallet.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>

namespace xrpl::test {

// Proposals, validations and manifests that carry a SHRINCS key are dropped while
// featureQuantumShrincs is disabled in the validated ledger.
class ShrincsPeerGate_test : public beast::unit_test::Suite
{
    static std::shared_ptr<CapturePeer>
    createPeer(jtx::Env& env)
    {
        return makeCapturePeer(env, randomKeyPair(KeyType::Secp256k1).first);
    }

    // A serialized manifest of `master`, signed by `signing` unless it is a revocation.
    static std::string
    manifestString(
        std::pair<PublicKey, SecretKey> const& master,
        std::optional<std::pair<PublicKey, SecretKey>> const& signing,
        std::uint32_t sequence)
    {
        auto const masterType = publicKeyType(master.first);
        if (!masterType)
            Throw<std::invalid_argument>("manifestString: unknown master key type");
        STObject st(sfGeneric);
        st[sfSequence] = sequence;
        st[sfPublicKey] = master.first;
        if (signing)
        {
            auto const signingType = publicKeyType(signing->first);
            if (!signingType)
                Throw<std::invalid_argument>("manifestString: unknown signing key type");
            st[sfSigningPubKey] = signing->first;
            sign(st, HashPrefix::Manifest, *signingType, signing->second);
        }
        sign(st, HashPrefix::Manifest, *masterType, master.second, sfMasterSignature);
        Serializer s;
        st.add(s);
        return std::string(static_cast<char const*>(s.data()), s.size());
    }

    static FeatureBitset
    features(bool shrincs)
    {
        auto const all = jtx::testableAmendments();
        return shrincs ? all : all - featureQuantumShrincs;
    }

    // true when the HashRouter already held `key`, i.e. the handler reached its suppression step
    static bool
    suppressed(jtx::Env& env, UInt256 const& key)
    {
        return !env.app().getHashRouter().addSuppressionPeer(key, 9999);
    }

    void
    testProposalShape()
    {
        testcase("Proposal key and signature shape");
        std::unordered_set<UInt256, beast::Uhash<>> const none;
        std::unordered_set<UInt256, beast::Uhash<>> const shrincsSet{featureQuantumShrincs};
        Rules const off{none};
        Rules const on{shrincsSet};

        auto const secp = randomKeyPair(KeyType::Secp256k1).first;
        auto const shr = randomKeyPair(KeyType::Shrincs).first;
        auto const ed = randomKeyPair(KeyType::Ed25519).first;
        std::string const s64(64, 'x'), s72(72, 'x'), s73(73, 'x'), s547(547, 'x'), s548(548, 'x'),
            s4619(4619, 'x'), s4620(4620, 'x'), s5776(5776, 'x'), s5777(5777, 'x'),
            s5778(5778, 'x');

        BEAST_EXPECT(xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s64), off));
        BEAST_EXPECT(xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s72), off));
        BEAST_EXPECT(
            !xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s73), off));
        // A SHRINCS signature is stateful, 548 to 4619 bytes, or stateless, exactly 5777 bytes.
        for (auto const* good : {&s548, &s4619, &s5777})
        {
            BEAST_EXPECT(
                xrpl::detail::proposalKeyAndSignatureValid(shr.slice(), makeSlice(*good), on));
            BEAST_EXPECT(
                !xrpl::detail::proposalKeyAndSignatureValid(shr.slice(), makeSlice(*good), off));
        }
        for (auto const* bad : {&s64, &s547, &s4620, &s5776, &s5778})
        {
            BEAST_EXPECTS(
                !xrpl::detail::proposalKeyAndSignatureValid(shr.slice(), makeSlice(*bad), on),
                std::to_string(bad->size()));
        }
        BEAST_EXPECT(!xrpl::detail::proposalKeyAndSignatureValid(ed.slice(), makeSlice(s64), on));
    }

    void
    testProposal()
    {
        testcase("SHRINCS proposal");
        for (bool const shrincs : {false, true})
        {
            jtx::Env env{*this, features(shrincs)};
            auto const peer = createPeer(env);

            auto const keys = randomKeyPair(KeyType::Shrincs);
            UInt256 const proposeHash{1};
            UInt256 const prevLedger{2};
            NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
            std::string const sig(PublicKey::kShrincsStatelessSignatureSize, 'x');

            auto const m = std::make_shared<protocol::TMProposeSet>();
            m->set_proposeseq(0);
            m->set_currenttxhash(proposeHash.data(), proposeHash.size());
            m->set_previousledger(prevLedger.data(), prevLedger.size());
            m->set_nodepubkey(keys.first.data(), keys.first.size());
            m->set_closetime(closeTime.time_since_epoch().count());
            m->set_signature(sig);
            peer->onMessage(m);

            auto const key = proposalUniqueId(
                proposeHash, prevLedger, 0, closeTime, keys.first.slice(), makeSlice(sig));
            BEAST_EXPECT(suppressed(env, key) == shrincs);
        }
    }

    void
    testValidation()
    {
        testcase("SHRINCS validation");
        for (bool const shrincs : {false, true})
        {
            jtx::Env env{*this, features(shrincs)};
            auto const peer = createPeer(env);

            auto const keys = randomKeyPair(KeyType::Shrincs);
            auto const val = std::make_shared<STValidation>(
                env.app().getTimeKeeper().closeTime(),
                keys.first,
                keys.second,
                calcNodeID(keys.first),
                [](STValidation& v) {
                    v.setFieldU32(sfLedgerSequence, 3);
                    v.setFieldH256(sfLedgerHash, UInt256{3});
                });
            Serializer s;
            val->add(s);

            auto const m = std::make_shared<protocol::TMValidation>();
            m->set_validation(s.data(), s.size());
            peer->onMessage(m);

            BEAST_EXPECT(suppressed(env, sha512Half(s.slice())) == shrincs);
        }
    }

    void
    testManifests()
    {
        testcase("Manifests with SHRINCS keys");
        for (bool const shrincs : {false, true})
        {
            jtx::Env env{*this, features(shrincs)};
            auto const peer = createPeer(env);
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            auto const& manifests = env.app().getValidatorManifests();

            auto const send = [&](std::string const& manifest) {
                auto const m = std::make_shared<protocol::TMManifests>();
                m->add_list()->set_stobject(manifest);
                overlay.onManifests(m, peer);
            };

            // a secp256k1 master key with a SHRINCS signing key
            auto const secpMaster = randomKeyPair(KeyType::Secp256k1);
            auto const shrSigning = randomKeyPair(KeyType::Shrincs);
            send(manifestString(secpMaster, shrSigning, 1));
            BEAST_EXPECT(
                (manifests.getSigningKey(secpMaster.first) == shrSigning.first) == shrincs);

            // a SHRINCS master key with a secp256k1 signing key
            auto const shrMaster = randomKeyPair(KeyType::Shrincs);
            auto const secpSigning = randomKeyPair(KeyType::Secp256k1);
            send(manifestString(shrMaster, secpSigning, 1));
            BEAST_EXPECT(
                (manifests.getSigningKey(shrMaster.first) == secpSigning.first) == shrincs);

            // a revocation carries no signing key and needs no amendment
            auto const revokedMaster = randomKeyPair(KeyType::Secp256k1);
            send(manifestString(
                revokedMaster, std::nullopt, std::numeric_limits<std::uint32_t>::max()));
            BEAST_EXPECT(manifests.revoked(revokedMaster.first));
        }
    }

    void
    testValidatorListCollection()
    {
        testcase("Validator list signed by a SHRINCS publisher key");
        using namespace std::chrono_literals;
        for (bool const shrincs : {false, true})
        {
            auto const publisher = randomKeyPair(KeyType::Secp256k1);
            auto const publisherSigning = randomKeyPair(KeyType::Shrincs);
            auto const validator = randomKeyPair(KeyType::Secp256k1).first;
            jtx::Env env{
                *this,
                jtx::envconfig([&publisher](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListKeys).append(strHex(publisher.first));
                    return cfg;
                }),
                features(shrincs)};
            auto const peer = createPeer(env);

            auto const expiration = env.timeKeeper().now() + 3600s;
            std::string const data = R"({"sequence":1,"expiration":)" +
                std::to_string(expiration.time_since_epoch().count()) +
                R"(,"validators":[{"validation_public_key":")" + strHex(validator) + R"("}]})";
            auto const sig = sign(publisherSigning.first, publisherSigning.second, makeSlice(data));

            auto const m = std::make_shared<protocol::TMValidatorListCollection>();
            m->set_version(2);
            m->set_manifest(base64Encode(manifestString(publisher, publisherSigning, 1)));
            auto* const blob = m->add_blobs();
            blob->set_blob(base64Encode(data));
            blob->set_signature(strHex(sig));
            peer->onMessage(m);

            BEAST_EXPECT(env.app().getValidators().listed(validator) == shrincs);
        }
    }

    // A SHRINCS transaction a peer relays while featureQuantumShrincs is disabled is not marked
    // BAD, so the same transaction applies once the amendment is enabled. A cluster peer's
    // transaction skips the relay's signature check and is judged by NetworkOPs' instead.
    void
    testRelayedTransaction(bool fromCluster)
    {
        using namespace jtx;
        testcase(
            fromCluster ? "SHRINCS transaction from a cluster peer"
                        : "SHRINCS transaction from a peer");

        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Shrincs};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        if (fromCluster)
            BEAST_EXPECT(env.app().getCluster().update(nodeKey, "shrincs-peer"));
        auto const peer = makeCapturePeer(env, nodeKey);

        auto const jt = env.jt(pay(alice, bob, XRP(10)));
        if (!BEAST_EXPECT(jt.stx))
            return;
        Serializer s;
        jt.stx->add(s);
        auto const m = std::make_shared<protocol::TMTransaction>();
        m->set_rawtransaction(std::string(static_cast<char const*>(s.data()), s.size()));
        m->set_status(protocol::tsNEW);
        peer->onMessage(m);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(!any(
            env.app().getHashRouter().getFlags(jt.stx->getTransactionID()) & HashRouterFlags::BAD));

        env.enableFeature(featureQuantumShrincs);
        env.close();
        auto const applied = env.rpc("submit", strHex(s.slice()))[jss::result];
        BEAST_EXPECTS(applied[jss::engine_result] == "tesSUCCESS", applied.toStyledString());
        env.close();
        BEAST_EXPECT(env.balance(bob) == XRP(1010));
    }

    // A manifest stored in the wallet database is applied when it is loaded only when its keys are
    // enabled under the rules in force.
    void
    testStoredManifest()
    {
        testcase("Stored SHRINCS manifest");
        jtx::Env const env{*this};
        DatabaseCon::Setup setup;
        setup.dataDir = std::filesystem::temp_directory_path() / "shrincs_peer_gate_manifests";
        std::filesystem::create_directories(setup.dataDir);
        std::string const dbName = "StoredManifest.sqlite";
        auto dbCon = makeTestWalletDB(setup, dbName, env.journal);

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = randomKeyPair(KeyType::Shrincs);
        auto m = deserializeManifest(manifestString(master, signing, 1));
        if (!BEAST_EXPECT(m))
            return;
        ManifestCache stored;
        // clang-tidy does not see that BEAST_EXPECT checks `m`
        // NOLINTBEGIN(bugprone-unchecked-optional-access)
        BEAST_EXPECT(
            stored.applyManifest(std::move(*m), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);
        // NOLINTEND(bugprone-unchecked-optional-access)
        stored.save(*dbCon, "ValidatorManifests", [](PublicKey const&) { return true; });

        std::unordered_set<UInt256, beast::Uhash<>> const none;
        std::unordered_set<UInt256, beast::Uhash<>> const shrincsSet{featureQuantumShrincs};
        for (bool const shrincs : {false, true})
        {
            ManifestCache loaded;
            loaded.load(*dbCon, "ValidatorManifests", Rules{shrincs ? shrincsSet : none});
            BEAST_EXPECTS(
                (loaded.getSigningKey(master.first) == signing.first) == shrincs,
                shrincs ? "with QuantumShrincs" : "without QuantumShrincs");
        }

        dbCon.reset();
        std::filesystem::remove_all(setup.dataDir);
    }

    // A cluster peer is known by its node key, which stands in for no SHRINCS signature: a
    // proposal by a SHRINCS key (PeerImp::checkPropose) and a transaction signed by one
    // (pq::hasPostQuantumSignature) are checked whatever the peer.
    void
    testClusterShrincs()
    {
        using namespace jtx;
        testcase("A cluster peer's SHRINCS signatures are checked");
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        auto const validator = randomKeyPair(KeyType::Shrincs);
        // The first round builds on a ledger with no amendments, which trusts no SHRINCS key: a
        // secp256k1 validator keeps the UNL from blocking it.
        auto const classical = randomKeyPair(KeyType::Secp256k1).first;
        Env env{
            *this,
            envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kClusterNodes)
                    .append(toBase58(TokenType::NodePublic, nodeKey));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, validator.first));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, classical));
                return cfg;
            }),
            features(true)};
        Account const alice{"alice", KeyType::Shrincs};
        env.fund(XRP(10'000), noripple(alice));
        env.close();
        BEAST_EXPECT(env.app().getValidators().trusted(validator.first));

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());
        auto const invalidSignatureCharged = [&peer] {
            return std::ranges::any_of(
                peer->charges(), [](auto const& c) { return c == resource::kFeeInvalidSignature; });
        };

        // A proposal in the name of a trusted SHRINCS validator with a forged signature.
        {
            UInt256 const proposeHash{1};
            UInt256 const prevLedger{2};
            NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
            RCLCxPeerPos::Proposal const proposal{
                prevLedger, 0, proposeHash, closeTime, closeTime, calcNodeID(validator.first)};
            auto sig = signDigest(validator.first, validator.second, proposal.signingHash());
            sig.data()[100] ^= 0xFF;
            auto const m = std::make_shared<protocol::TMProposeSet>();
            m->set_proposeseq(0);
            m->set_currenttxhash(proposeHash.data(), proposeHash.size());
            m->set_previousledger(prevLedger.data(), prevLedger.size());
            m->set_nodepubkey(validator.first.data(), validator.first.size());
            m->set_closetime(closeTime.time_since_epoch().count());
            m->set_signature(sig.data(), sig.size());
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(invalidSignatureCharged());
        }

        // A transaction signed by a SHRINCS key with a forged signature, on a server that is not
        // a validator.
        {
            auto const seq = env.seq(alice);
            STObject forged = *env.jt(noop(alice)).stx;
            auto sig = forged.getFieldVL(sfTxnSignature);
            sig[100] ^= 0xFF;
            forged.setFieldVL(sfTxnSignature, sig);
            Serializer ser;
            forged.add(ser);
            auto const message = std::make_shared<protocol::TMTransaction>();
            message->set_rawtransaction(ser.data(), ser.size());
            message->set_status(protocol::tsNEW);
            auto const charged = peer->charges().size();
            peer->onMessage(message);
            env.app().getJobQueue().rendezvous();
            env.close();
            BEAST_EXPECT(env.seq(alice) == seq);
            BEAST_EXPECT(peer->charges().size() > charged);
        }
    }

public:
    void
    run() override
    {
        testProposalShape();
        testProposal();
        testValidation();
        testManifests();
        testValidatorListCollection();
        testRelayedTransaction(false);
        testRelayedTransaction(true);
        testStoredManifest();
        testClusterShrincs();
    }
};

BEAST_DEFINE_TESTSUITE(ShrincsPeerGate, overlay, xrpl);

}  // namespace xrpl::test
