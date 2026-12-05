#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/overlay/CapturePeer.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/Slot.h>
#include <xrpld/overlay/detail/ManifestLookup.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>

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
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

// Proposals, validations, manifests and squelches that carry a uov key are dropped while
// featureQuantumUOV is disabled in the validated ledger.
class UOVPeerGate_test : public beast::unit_test::Suite
{
    static std::shared_ptr<CapturePeer>
    createPeer(jtx::Env& env)
    {
        return makeCapturePeer(env, randomKeyPair(KeyType::Secp256k1).first);
    }

    // true when the HashRouter already held `key`, i.e. the handler reached its suppression step
    static bool
    suppressed(jtx::Env& env, UInt256 const& key)
    {
        return !env.app().getHashRouter().addSuppressionPeer(key, 9999);
    }

    static FeatureBitset
    uovFeatures(bool uov)
    {
        auto const all = jtx::testableAmendments();
        return uov ? all : all - featureQuantumUOV;
    }

    // Whether `peer` was sent a message relayed for the validator key `validator`, once the jobs
    // the received message queued have run.
    static bool
    relayedFor(jtx::Env& env, CapturePeer const& peer, PublicKey const& validator)
    {
        env.app().getJobQueue().rendezvous();
        return std::ranges::any_of(
            peer.sent(), [&validator](auto const& m) { return m->getValidatorKey() == validator; });
    }

    // Apply the manifest of `master` with the uov signing key `signing`.
    static void
    applyUOVManifest(
        jtx::Env& env,
        std::pair<PublicKey, SecretKey> const& master,
        jtx::UOVValidatorKey const& signing,
        std::uint32_t sequence)
    {
        auto m = deserializeManifest(jtx::uovValidatorManifest(master, signing, sequence));
        if (!m)
            Throw<std::runtime_error>("applyUOVManifest: manifest does not deserialize");
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        if (disposition != ManifestDisposition::Accepted)
            Throw<std::runtime_error>("applyUOVManifest: manifest not accepted");
    }

    // A validation signed by the uov key `signing`, serialized.
    static Serializer
    uovValidation(jtx::Env& env, jtx::UOVValidatorKey const& signing, NodeID const& nodeID)
    {
        auto const val = std::make_shared<STValidation>(
            env.app().getTimeKeeper().closeTime(),
            signing.reference,
            signing.seed,
            nodeID,
            [](STValidation& v) {
                v.setFieldU32(sfLedgerSequence, 3);
                v.setFieldH256(sfLedgerHash, UInt256{3});
            });
        Serializer s;
        val->add(s);
        return s;
    }

    // A proposal signed by the uov key `signing`, with its suppression key.
    static std::pair<std::shared_ptr<protocol::TMProposeSet>, UInt256>
    uovProposal(jtx::Env& env, jtx::UOVValidatorKey const& signing)
    {
        UInt256 const proposeHash{1};
        UInt256 const prevLedger{2};
        NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
        RCLCxPeerPos::Proposal const proposal{
            prevLedger, 0, proposeHash, closeTime, closeTime, calcNodeID(signing.reference)};
        auto const sig = signDigest(signing.reference, signing.seed, proposal.signingHash());

        auto const m = std::make_shared<protocol::TMProposeSet>();
        m->set_proposeseq(0);
        m->set_currenttxhash(proposeHash.data(), proposeHash.size());
        m->set_previousledger(prevLedger.data(), prevLedger.size());
        m->set_nodepubkey(signing.reference.data(), signing.reference.size());
        m->set_closetime(closeTime.time_since_epoch().count());
        m->set_signature(sig.data(), sig.size());
        return {
            m,
            proposalUniqueId(
                proposeHash,
                prevLedger,
                0,
                closeTime,
                signing.reference.slice(),
                Slice(sig.data(), sig.size()))};
    }

    void
    testUOVProposalShape()
    {
        testcase("Proposal key and signature shape");
        // Rules keeps a reference to its presets, so they outlive it.
        using Amendments = std::unordered_set<UInt256, beast::Uhash<>>;
        Amendments const onSet{featureQuantumUOV};
        Amendments const offSet;
        Rules const on{onSet};
        Rules const off{offSet};

        auto const secp = randomKeyPair(KeyType::Secp256k1).first;
        auto const ed = randomKeyPair(KeyType::Ed25519).first;
        auto const reference = jtx::randomUOVValidatorKey().reference;
        auto const accountReference = pq::makeReference(calcAccountID(reference));
        std::string const s64(64, 'x'), s72(72, 'x'), s73(73, 'x'), s134(134, 'x'), s135(135, 'x'),
            s136(136, 'x');
        auto const valid = [](Slice const& key, std::string const& sig, Rules const& rules) {
            return xrpl::detail::proposalKeyAndSignatureValid(key, makeSlice(sig), rules);
        };

        BEAST_EXPECT(valid(secp.slice(), s64, off));
        BEAST_EXPECT(valid(secp.slice(), s72, off));
        BEAST_EXPECT(!valid(secp.slice(), s73, off));
        BEAST_EXPECT(!valid(ed.slice(), s64, on));

        // A validator reference, with a signature of exactly 135 bytes, only with
        // featureQuantumUOV.
        BEAST_EXPECT(valid(reference.slice(), s135, on));
        BEAST_EXPECT(!valid(reference.slice(), s135, off));
        BEAST_EXPECT(!valid(reference.slice(), s134, on));
        BEAST_EXPECT(!valid(reference.slice(), s136, on));
        BEAST_EXPECT(!valid(reference.slice(), s64, on));
        BEAST_EXPECT(!valid(makeSlice(accountReference), s135, on));
    }

    void
    testUOVManifests()
    {
        testcase("Manifests with a uov signing key");
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
            auto const peer = createPeer(env);
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            auto const& manifests = env.app().getValidatorManifests();

            auto const send = [&](std::string const& manifest) {
                auto const m = std::make_shared<protocol::TMManifests>();
                m->add_list()->set_stobject(manifest);
                overlay.onManifests(m, peer);
            };

            // A secp256k1 or Ed25519 master over a uov signing key: accepted with
            // featureQuantumUOV.
            for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519})
            {
                auto const master = randomKeyPair(type);
                auto const signing = jtx::randomUOVValidatorKey();
                send(jtx::uovValidatorManifest(master, signing, 1));
                BEAST_EXPECT((manifests.getSigningKey(master.first) == signing.reference) == uov);
            }

            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }
    }

    void
    testUOVMasterManifest()
    {
        testcase("Manifest with a uov master key");
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            auto const& manifests = env.app().getValidatorManifests();

            auto const send = [&](std::string const& manifest) {
                auto const m = std::make_shared<protocol::TMManifests>();
                m->add_list()->set_stobject(manifest);
                overlay.onManifests(m, peer);
            };

            // A uov master over a uov signing key, about 93.5 KB: accepted with
            // featureQuantumUOV, and the validator is known by its reference.
            auto const master = jtx::randomUOVValidatorKey();
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = jtx::uovMasterManifest(master, signing, 1);
            BEAST_EXPECTS(manifest.size() > 93000, std::to_string(manifest.size()));
            send(manifest);
            BEAST_EXPECT((manifests.getSigningKey(master.reference) == signing.reference) == uov);

            if (uov)
            {
                auto const s = uovValidation(env, signing, calcNodeID(master.reference));
                auto const m = std::make_shared<protocol::TMValidation>();
                m->set_validation(s.data(), s.size());
                peer->onMessage(m);
                BEAST_EXPECT(relayedFor(env, *other, signing.reference));
                BEAST_EXPECT(suppressed(env, sha512Half(s.slice())));
            }

            // A uov master over a secp256k1 signing key: refused.
            auto const classicalUnder = jtx::randomUOVValidatorKey();
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            send(jtx::uovMasterManifest(classicalUnder, secp, 1));
            BEAST_EXPECT(manifests.getSigningKey(classicalUnder.reference) != secp.first);

            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }
    }

    void
    testUOVValidation()
    {
        testcase("Validation by a uov validator reference");
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const nodeID = calcNodeID(master.first);

        // A current manifest: the validation reaches the HashRouter and is relayed.
        {
            jtx::Env env{*this, uovFeatures(true)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            applyUOVManifest(env, master, signing, 1);

            auto const s = uovValidation(env, signing, nodeID);
            auto const m = std::make_shared<protocol::TMValidation>();
            m->set_validation(s.data(), s.size());
            peer->onMessage(m);
            BEAST_EXPECT(relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(suppressed(env, sha512Half(s.slice())));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }

        // No manifest, or a rotated key: dropped, not charged, not relayed.
        for (bool const rotated : {false, true})
        {
            jtx::Env env{*this, uovFeatures(true)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            if (rotated)
            {
                applyUOVManifest(env, master, signing, 1);
                applyUOVManifest(env, master, jtx::randomUOVValidatorKey(), 2);
            }

            auto const s = uovValidation(env, signing, nodeID);
            auto const m = std::make_shared<protocol::TMValidation>();
            m->set_validation(s.data(), s.size());
            peer->onMessage(m);
            BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(!suppressed(env, sha512Half(s.slice())));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }

        // Without featureQuantumUOV the reference is a key of unknown type.
        {
            jtx::Env env{*this, uovFeatures(false)};
            auto const peer = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            applyUOVManifest(env, master, signing, 1);

            auto const s = uovValidation(env, signing, nodeID);
            auto const m = std::make_shared<protocol::TMValidation>();
            m->set_validation(s.data(), s.size());
            peer->onMessage(m);
            BEAST_EXPECT(!suppressed(env, sha512Half(s.slice())));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeInvalidData);
        }
    }

    void
    testUOVProposal()
    {
        testcase("Proposal by a uov validator reference");
        auto const master = randomKeyPair(KeyType::Secp256k1);

        // A server that relays untrusted proposals relays one of a current manifest.
        auto const relayUntrusted = [] {
            return jtx::envconfig([](std::unique_ptr<Config> cfg) {
                cfg->relayUntrustedProposals = 1;
                return cfg;
            });
        };

        // A current manifest: the proposal reaches the HashRouter and is relayed.
        {
            jtx::Env env{*this, relayUntrusted(), uovFeatures(true)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            applyUOVManifest(env, master, signing, 1);

            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            BEAST_EXPECT(relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(suppressed(env, key));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }

        // No manifest, or a rotated key: dropped, not charged, not relayed.
        for (bool const rotated : {false, true})
        {
            jtx::Env env{*this, relayUntrusted(), uovFeatures(true)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            if (rotated)
            {
                applyUOVManifest(env, master, signing, 1);
                applyUOVManifest(env, master, jtx::randomUOVValidatorKey(), 2);
            }

            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(!suppressed(env, key));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
        }

        // Without featureQuantumUOV the reference is a key of unknown type.
        {
            jtx::Env env{*this, uovFeatures(false)};
            auto const peer = createPeer(env);
            auto const signing = jtx::randomUOVValidatorKey();
            applyUOVManifest(env, master, signing, 1);

            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            BEAST_EXPECT(!suppressed(env, key));
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeInvalidSignature);
        }
    }

    void
    testUOVSquelch()
    {
        testcase("Squelch by a uov validator reference");
        // Rules keeps a reference to its presets, so they outlive it.
        using Amendments = std::unordered_set<UInt256, beast::Uhash<>>;
        Amendments const onSet{featureQuantumUOV};
        Amendments const offSet;
        Rules const on{onSet};
        Rules const off{offSet};
        auto const signing = jtx::randomUOVValidatorKey();
        auto const accountReference = pq::makeReference(calcAccountID(signing.reference));
        auto const secp = randomKeyPair(KeyType::Secp256k1).first;

        // Receiving: a reference only with featureQuantumUOV.
        BEAST_EXPECT(xrpl::detail::squelchValidatorKeyValid(signing.reference.slice(), on));
        BEAST_EXPECT(!xrpl::detail::squelchValidatorKeyValid(signing.reference.slice(), off));
        BEAST_EXPECT(!xrpl::detail::squelchValidatorKeyValid(makeSlice(accountReference), on));
        BEAST_EXPECT(xrpl::detail::squelchValidatorKeyValid(secp.slice(), off));

        // Sending: a reference only with featureQuantumUOV in the validated ledger.
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
            auto const peer = createPeer(env);
            auto const& handler = static_cast<reduce_relay::SquelchHandler const&>(
                dynamic_cast<OverlayImpl&>(env.app().getOverlay()));

            auto const before = peer->sent().size();
            handler.squelch(signing.reference, peer->id(), 300);
            handler.unsquelch(signing.reference, peer->id());
            BEAST_EXPECT(peer->sent().size() == before + (uov ? 2 : 0));

            handler.squelch(secp, peer->id(), 300);
            BEAST_EXPECT(peer->sent().size() == before + (uov ? 3 : 1));
        }
    }

    void
    testUovListKeptUncharged()
    {
        testcase("A kept uov publisher list does not charge the peer that relays it");
        using namespace std::chrono_literals;

        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();
        auto const reference = strHex(master.reference);
        jtx::Env env{
            *this,
            jtx::envconfig([&reference](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidatorListKeys).append(reference);
                return cfg;
            }),
            jtx::testableAmendments() - featureQuantumUOV};

        auto const validator = randomKeyPair(KeyType::Secp256k1).first;
        auto const expiration = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
        auto const blob = base64Encode(
            R"({"sequence":1,"expiration":)" + std::to_string(expiration) +
            R"(,"validators":[{"validation_public_key":")" + strHex(validator) + R"("}]})");

        auto const m = std::make_shared<protocol::TMValidatorListCollection>();
        m->set_manifest(base64Encode(jtx::uovMasterManifest(master, signing, 1)));
        m->set_version(2);
        auto& entry = *m->add_blobs();
        entry.set_blob(blob);
        entry.set_signature(strHex(jtx::uovSign(signing, makeSlice(base64Decode(blob)))));

        auto const peer = createPeer(env);
        peer->onMessage(m);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        BEAST_EXPECT(!env.app().getValidators().listed(validator));
    }

    void
    testManifestsReceiveBound()
    {
        testcase("TMManifests receive bound follows QuantumUOV");
        for (bool const uov : {false, true})
        {
            jtx::Env env{
                *this,
                uov ? jtx::testableAmendments() : jtx::testableAmendments() - featureQuantumUOV};
            auto const peer = createPeer(env);
            // Without QuantumUOV, the configured counts of manifests with no uov key (Quantum is
            // enabled, so Dilithium keys); with it, the bound that holds the largest manifest.
            auto const expected = uov ? kMaxManifestsMessageBytes
                                      : (kMaxTrustedCount + kMaxUntrustedCount) *
                    (kMaxDilithiumManifestBytes + kManifestFramingBytes);
            BEAST_EXPECTS(
                peer->maxManifestsMessageSize() == expected,
                std::to_string(peer->maxManifestsMessageSize()));
        }
    }

    void
    testUovManifestCost()
    {
        testcase("An untrusted uov manifest expands each key once; an invalid one is charged");
        jtx::Env env{*this};
        auto const peer = createPeer(env);
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const& manifests = env.app().getValidatorManifests();
        auto const send = [&](std::string const& manifest) {
            auto const m = std::make_shared<protocol::TMManifests>();
            m->add_list()->set_stobject(manifest);
            overlay.onManifests(m, peer);
        };

        // A secp256k1 master over a uov signing key: one key form, one expansion.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const before = pq::expansionCount();
            send(jtx::uovValidatorManifest(master, signing, 1));
            BEAST_EXPECT(manifests.getSigningKey(master.first) == signing.reference);
            BEAST_EXPECTS(
                pq::expansionCount() - before == 1, std::to_string(pq::expansionCount() - before));
        }
        // A uov master over a uov signing key: two key forms, two expansions.
        {
            auto const master = jtx::randomUOVValidatorKey();
            auto const signing = jtx::randomUOVValidatorKey();
            auto const before = pq::expansionCount();
            send(jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECT(manifests.getSigningKey(master.reference) == signing.reference);
            BEAST_EXPECTS(
                pq::expansionCount() - before == 2, std::to_string(pq::expansionCount() - before));
        }

        // A uov manifest whose signature does not verify costs an expansion: the sender is
        // charged for it.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto manifest = jtx::uovValidatorManifest(master, signing, 1);
            // The last bytes are the master signature's; flip one inside the signature by
            // the uov signing key, which comes before the master key's.
            STObject st(sfGeneric);
            SerialIter sit(manifest.data(), manifest.size());
            st.set(sit);
            auto sig = st.getFieldVL(sfSignature);
            sig[0] ^= 0xFF;
            st.setFieldVL(sfSignature, sig);
            Serializer s;
            st.add(s);
            auto const charged = peer->charges().size();
            send(std::string(s.slice().begin(), s.slice().end()));
            BEAST_EXPECT(!manifests.getSequence(master.first));
            BEAST_EXPECT(
                peer->charges().size() == charged + 1 &&
                peer->charges().back() == resource::kFeeInvalidSignature);
        }
    }

    void
    testManifestGossipOff()
    {
        testcase("[manifest_gossip] 0 drops each received TMManifests message");

        Config config;
        BEAST_EXPECT(config.manifestGossip);
        config.loadFromString(std::string("[") + Sections::kManifestGossip + "]\n0\n");
        BEAST_EXPECT(!config.manifestGossip);

        auto const master = jtx::randomUOVValidatorKey();
        auto const manifest = jtx::uovMasterManifest(master, jtx::randomUOVValidatorKey(), 1);
        auto const message = std::make_shared<protocol::TMManifests>();
        message->add_list()->set_stobject(manifest);

        // With the default, the same message applies the manifest.
        {
            jtx::Env env{*this};
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            overlay.onManifests(message, createPeer(env));
            BEAST_EXPECT(env.app().getValidatorManifests().getSequence(master.reference) == 1);
        }

        std::string logs;
        Peer::ID peerID = 0;
        {
            jtx::Env env{
                *this,
                jtx::envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->manifestGossip = false;
                    return cfg;
                }),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Warning};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            peerID = peer->id();
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            overlay.onManifests(message, peer);
            env.app().getJobQueue().rendezvous();

            BEAST_EXPECT(!env.app().getValidatorManifests().getSequence(master.reference));
            BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
            BEAST_EXPECTS(other->sent().empty(), std::to_string(other->sent().size()));
        }
        auto const line =
            "Manifest gossip off: dropped 1 manifests from peer " + std::to_string(peerID);
        BEAST_EXPECTS(logs.find(line) != std::string::npos, logs);
    }

    void
    testUovMasterKeyCached()
    {
        testcase("A uov master key is expanded once for its manifests");
        auto const listed = jtx::randomUOVValidatorKey();
        auto const unlisted = jtx::randomUOVValidatorKey();
        auto const listedText = strHex(listed.reference);
        jtx::Env env{*this, jtx::envconfig([&listedText](std::unique_ptr<Config> cfg) {
                         cfg->section(Sections::kValidators).append(listedText);
                         return cfg;
                     })};
        auto const peer = createPeer(env);
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const& manifests = env.app().getValidatorManifests();
        auto const send = [&](std::string const& manifest) {
            auto const m = std::make_shared<protocol::TMManifests>();
            m->add_list()->set_stobject(manifest);
            overlay.onManifests(m, peer);
        };

        // A listed master's key stays expanded, an unlisted one's is cached: the next
        // manifest of each master expands only its new signing key.
        for (auto const* master : {&listed, &unlisted})
        {
            send(jtx::uovMasterManifest(*master, jtx::randomUOVValidatorKey(), 1));
            auto const next = jtx::randomUOVValidatorKey();
            auto const before = pq::expansionCount();
            send(jtx::uovMasterManifest(*master, next, 2));
            BEAST_EXPECT(manifests.getSigningKey(master->reference) == next.reference);
            BEAST_EXPECTS(
                pq::expansionCount() - before == 1, std::to_string(pq::expansionCount() - before));
        }
    }

    void
    testClusterUovProposal()
    {
        testcase("A cluster peer's proposal by a uov key is signature-checked");
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = jtx::randomUOVValidatorKey();
        auto const classical = randomKeyPair(KeyType::Secp256k1);
        jtx::Env env{
            *this,
            jtx::envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kClusterNodes)
                    .append(toBase58(TokenType::NodePublic, nodeKey));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, master.first));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, classical.first));
                return cfg;
            }),
            uovFeatures(true)};
        applyUOVManifest(env, master, signing, 1);
        env.close();
        BEAST_EXPECT(env.app().getValidators().trusted(signing.reference));

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());

        // A forged signature in the name of a trusted uov validator: refused and charged.
        {
            auto const [m, key] = uovProposal(env, signing);
            auto sig = m->signature();
            sig[0] = static_cast<char>(sig[0] ^ 0xFF);
            m->set_signature(sig);
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(std::ranges::any_of(peer->charges(), [](auto const& c) {
                return c == resource::kFeeInvalidSignature;
            }));
        }

        // A secp256k1 proposal from a cluster peer is not checked, as before.
        {
            UInt256 const proposeHash{3};
            UInt256 const prevLedger{4};
            NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
            RCLCxPeerPos::Proposal const proposal{
                prevLedger, 0, proposeHash, closeTime, closeTime, calcNodeID(classical.first)};
            auto sig = signDigest(classical.first, classical.second, proposal.signingHash());
            sig.data()[sig.size() - 1] ^= 0x01;
            auto const m = std::make_shared<protocol::TMProposeSet>();
            m->set_proposeseq(0);
            m->set_currenttxhash(proposeHash.data(), proposeHash.size());
            m->set_previousledger(prevLedger.data(), prevLedger.size());
            m->set_nodepubkey(classical.first.data(), classical.first.size());
            m->set_closetime(closeTime.time_since_epoch().count());
            m->set_signature(sig.data(), sig.size());
            auto const charged = peer->charges().size();
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(peer->charges().size() == charged);
        }
    }

    void
    testManifestsSplit()
    {
        testcase("TMManifests split at the byte budget");
        // Five manifests of 100 bytes take 108 bytes each with framing.
        std::vector<std::string> const manifests{
            std::string(100, 'a'),
            std::string(100, 'b'),
            std::string(100, 'c'),
            std::string(100, 'd'),
            std::string(100, 'e'),
        };
        std::vector<std::string_view> const views(manifests.begin(), manifests.end());

        auto const counts = [this, &views](std::size_t budget) {
            std::vector<int> result;
            for (auto const& m : xrpl::detail::splitManifests(views, budget))
            {
                BEAST_EXPECT(m.ByteSizeLong() <= budget);
                result.push_back(m.list_size());
            }
            return result;
        };

        // At the budget, one past it, and one short of it.
        BEAST_EXPECT((counts(3 * 108) == std::vector<int>{3, 2}));
        BEAST_EXPECT((counts((3 * 108) + 1) == std::vector<int>{3, 2}));
        BEAST_EXPECT((counts((3 * 108) - 1) == std::vector<int>{2, 2, 1}));
        BEAST_EXPECT((counts(5 * 108) == std::vector<int>{5}));
        BEAST_EXPECT(xrpl::detail::splitManifests({}, 108).empty());

        // The order of the manifests is kept.
        auto const messages = xrpl::detail::splitManifests(views, 2 * 108);
        std::string joined;
        for (auto const& m : messages)
        {
            for (auto const& entry : m.list())
                joined += entry.stobject().front();
        }
        BEAST_EXPECT(joined == "abcde");
    }

    // A ledger that records the keys of the entries read from it. With `seq`, it reports that
    // ledger sequence, as a later validated ledger with the same entries would.
    class ReadRecordingView final : public ReadView
    {
    public:
        explicit ReadRecordingView(
            ReadView const& base,
            std::optional<LedgerIndex> seq = std::nullopt)
            : base_(base), header_(base.header())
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
        mutable std::unordered_set<uint256, beast::Uhash<>> reads_;
    };

    // A server on a network whose id requires sfNetworkID, as an unsigned SetManifest does.
    static std::unique_ptr<Config>
    manifestConfig()
    {
        return jtx::envconfig([](std::unique_ptr<Config> cfg) {
            cfg->networkId = 21337;
            return cfg;
        });
    }

    // Fund the account of `masterKey`, which pays for its manifest. No key signs for the account
    // of a uov master reference, so it is funded by a payment and sets no flags.
    static void
    fundMasterAccount(jtx::Env& env, PublicKey const& masterKey)
    {
        env.fund(jtx::XRP(1000), jtx::noripple(jtx::Account{"master", calcAccountID(masterKey)}));
        env.close();
    }

    // Publish `manifest` with SetManifest and return the engine result.
    static std::string
    publish(jtx::Env& env, std::string const& manifest)
    {
        return jtx::submitManifest(env, manifest)[jss::engine_result].asString();
    }

    // Trust the validator of `masterKey`, without a ledger close, so no close reads its manifest.
    static void
    trust(jtx::Env& env, PublicKey const& masterKey)
    {
        auto& validators = env.app().getValidators();
        if (!validators.load(std::nullopt, {toNodePublicText(masterKey)}, {}))
            Throw<std::runtime_error>("trust: the validator key does not load");
        std::ignore = validators.updateTrusted(
            {},
            env.timeKeeper().now(),
            env.app().getOPs(),
            env.app().getOverlay(),
            env.app().getHashRouter(),
            true,
            true);
    }

    void
    testLedgerKeyForm()
    {
        testcase("A validation or proposal by a reference verifies from the ledger");
        for (bool const proposal : {false, true})
        {
            jtx::Env env{*this, manifestConfig(), uovFeatures(true)};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const master = jtx::randomUOVValidatorKey();
            auto const signing = jtx::randomUOVValidatorKey();
            fundMasterAccount(env, master.reference);
            BEAST_EXPECT(publish(env, jtx::uovMasterManifest(master, signing, 1)) == "tesSUCCESS");
            env.close();

            // Trusted after the closes, and no manifest is gossiped: the key form is only in the
            // last validated ledger.
            trust(env, master.reference);
            BEAST_EXPECT(env.app().getValidators().trusted(master.reference));
            auto& manifests = env.app().getValidatorManifests();
            BEAST_EXPECT(!manifests.getSigningKeyForm(signing.reference));

            // The first message misses: it is dropped, and a job applies the trusted copies of
            // the ledger. The second message verifies with the key form the job applied.
            auto const twice = [&](auto const& m) {
                peer->onMessage(m);
                BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
                BEAST_EXPECT(manifests.getSigningKeyForm(signing.reference));
                peer->onMessage(m);
                env.app().getJobQueue().rendezvous();
            };
            if (proposal)
            {
                auto const [m, key] = uovProposal(env, signing);
                twice(m);
                BEAST_EXPECT(suppressed(env, key));
            }
            else
            {
                auto const s = uovValidation(env, signing, calcNodeID(master.reference));
                auto const m = std::make_shared<protocol::TMValidation>();
                m->set_validation(s.data(), s.size());
                twice(m);
                BEAST_EXPECT(suppressed(env, sha512Half(s.slice())));
            }
            BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
            BEAST_EXPECT(std::ranges::none_of(peer->charges(), [](auto const& c) {
                return c == resource::kFeeInvalidSignature;
            }));
            BEAST_EXPECT(manifests.getSigningKeyForm(signing.reference));
            BEAST_EXPECT(manifests.getMasterKey(signing.reference) == master.reference);
        }
    }

    void
    testLedgerKeyFormBeforePublication()
    {
        testcase("A validation before its SetManifest is validated is dropped, not charged");
        jtx::Env env{*this, manifestConfig(), uovFeatures(true)};
        auto const peer = createPeer(env);
        auto const other = createPeer(env);
        auto const master = jtx::randomUOVValidatorKey();
        auto const signing = jtx::randomUOVValidatorKey();
        fundMasterAccount(env, master.reference);
        trust(env, master.reference);

        // In the open ledger only.
        BEAST_EXPECT(publish(env, jtx::uovMasterManifest(master, signing, 1)) == "tesSUCCESS");

        auto const s = uovValidation(env, signing, calcNodeID(master.reference));
        auto const m = std::make_shared<protocol::TMValidation>();
        m->set_validation(s.data(), s.size());
        peer->onMessage(m);
        BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
        BEAST_EXPECT(!suppressed(env, sha512Half(s.slice())));
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);

        // Once validated, the job the next miss adds applies the manifest, and the same
        // validation is accepted.
        env.close();
        peer->onMessage(m);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(env.app().getValidatorManifests().getSigningKeyForm(signing.reference));
        peer->onMessage(m);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(suppressed(env, sha512Half(s.slice())));
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeTrivialPeer);
    }

    // A ledger entry at `kl` that mirrors `manifest`, as SetManifest writes one.
    static std::shared_ptr<SLE>
    manifestEntry(Keylet const& kl, AccountID const& account, std::string const& manifest)
    {
        SerialIter sit{makeSlice(manifest)};
        STObject const st{sit, sfGeneric};
        auto sle = std::make_shared<SLE>(kl);
        sle->setAccountID(sfAccount, account);
        sle->setFieldU32(sfSequence, st.getFieldU32(sfSequence));
        sle->setFieldVL(sfPublicKey, st.getFieldVL(sfPublicKey));
        sle->setFieldVL(sfMasterSignature, st.getFieldVL(sfMasterSignature));
        sle->setFieldVL(sfSigningPubKey, st.getFieldVL(sfSigningPubKey));
        sle->setFieldVL(sfSignature, st.getFieldVL(sfSignature));
        sle->setFieldH256(sfPreviousTxnID, uint256{});
        sle->setFieldU32(sfPreviousTxnLgrSeq, 0);
        return sle;
    }

    // Looks `reference` up as a peer message does. On a miss, runs the job the miss added and
    // looks again, as the next message would.
    static std::shared_ptr<Blob const>
    lookUp(
        jtx::Env& env,
        ManifestLookup& lookup,
        PublicKey const& reference,
        std::shared_ptr<ReadView const> const& view,
        ManifestCache& cache)
    {
        auto const& validators = env.app().getValidators();
        auto& jobQueue = env.app().getJobQueue();
        if (auto form = lookup.keyFromLedger(reference, view, cache, validators, jobQueue))
            return form;
        jobQueue.rendezvous();
        return lookup.keyFromLedger(reference, view, cache, validators, jobQueue);
    }

    void
    testManifestLookup()
    {
        testcase("ManifestLookup reads trusted copies only, checks them, and bounds its misses");
        jtx::Env env{*this, manifestConfig(), uovFeatures(true)};

        // A trusted validator with a uov master key, and an untrusted one with a classical master
        // key over a uov signing key. Both publish.
        auto const trustedMaster = jtx::randomUOVValidatorKey();
        auto const trustedSigning = jtx::randomUOVValidatorKey();
        auto const untrustedMaster = randomKeyPair(KeyType::Ed25519);
        auto const untrustedSigning = jtx::randomUOVValidatorKey();
        fundMasterAccount(env, trustedMaster.reference);
        fundMasterAccount(env, untrustedMaster.first);
        BEAST_EXPECT(
            publish(env, jtx::uovMasterManifest(trustedMaster, trustedSigning, 1)) == "tesSUCCESS");
        BEAST_EXPECT(
            publish(env, jtx::uovValidatorManifest(untrustedMaster, untrustedSigning, 1)) ==
            "tesSUCCESS");
        env.close();
        trust(env, trustedMaster.reference);

        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        BEAST_EXPECT(validated->exists(keylet::manifest(untrustedSigning.reference)));
        auto const& validators = env.app().getValidators();

        auto& jobQueue = env.app().getJobQueue();

        // A restart: an empty cache finds the trusted signing key in the ledger. The first look
        // misses and adds the job that reads the ledger; the next look finds the key.
        {
            ManifestCache cache;
            ManifestLookup lookup{env.journal};
            BEAST_EXPECT(!lookup.keyFromLedger(
                trustedSigning.reference, validated, cache, validators, jobQueue));
            jobQueue.rendezvous();
            auto const form = lookup.keyFromLedger(
                trustedSigning.reference, validated, cache, validators, jobQueue);
            BEAST_EXPECT(form && *form == trustedSigning.keyForm);
            BEAST_EXPECT(cache.getMasterKey(trustedSigning.reference) == trustedMaster.reference);
            BEAST_EXPECT(lookup.missCount() == 0);
        }

        // An untrusted reference: no read at its own keylets and no key expansion.
        {
            ManifestCache cache;
            auto held =
                deserializeManifest(jtx::uovMasterManifest(trustedMaster, trustedSigning, 1));
            if (!BEAST_EXPECT(held))
                return;
            BEAST_EXPECT(
                cache.applyManifest(std::move(*held), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);

            ManifestLookup lookup{env.journal};
            auto const view = std::make_shared<ReadRecordingView const>(*validated);
            auto const expansions = pq::expansionCount();
            BEAST_EXPECT(!lookUp(env, lookup, untrustedSigning.reference, view, cache));
            BEAST_EXPECT(pq::expansionCount() == expansions);
            BEAST_EXPECT(!view->wasRead(keylet::manifest(untrustedSigning.reference)));
            BEAST_EXPECT(!view->wasRead(keylet::manifest(untrustedMaster.first)));
            BEAST_EXPECT(view->wasRead(keylet::manifest(trustedMaster.reference)));
            BEAST_EXPECT(
                cache.getMasterKey(untrustedSigning.reference) == untrustedSigning.reference);
            BEAST_EXPECT(lookup.missCount() == 1);

            // A repeated miss in the same validated ledger reads nothing and adds no job.
            auto const again = std::make_shared<ReadRecordingView const>(*validated);
            BEAST_EXPECT(!lookup.keyFromLedger(
                untrustedSigning.reference, again, cache, validators, jobQueue));
            jobQueue.rendezvous();
            BEAST_EXPECT(again->readCount() == 0);
        }

        // A copy at the trusted reference whose key form does not hash to it is refused, even
        // though it is a validly signed manifest of another key.
        {
            auto const other = jtx::randomUOVValidatorKey();
            auto const otherSigning = jtx::randomUOVValidatorKey();
            auto const view = std::make_shared<OpenView>(&*validated);
            view->rawReplace(manifestEntry(
                keylet::manifest(trustedMaster.reference),
                calcAccountID(trustedMaster.reference),
                jtx::uovMasterManifest(other, otherSigning, 2)));

            ManifestCache cache;
            ManifestLookup lookup{env.journal};
            BEAST_EXPECT(!lookUp(env, lookup, otherSigning.reference, view, cache));
            BEAST_EXPECT(!lookUp(env, lookup, trustedSigning.reference, view, cache));
            BEAST_EXPECT(!cache.getSequence(other.reference));
            BEAST_EXPECT(cache.getMasterKey(otherSigning.reference) == otherSigning.reference);
        }

        // A trusted copy whose signature does not verify is refused once: the next validated
        // ledger with the same copy reads it but does not verify it again.
        {
            auto entry = manifestEntry(
                keylet::manifest(trustedMaster.reference),
                calcAccountID(trustedMaster.reference),
                jtx::uovMasterManifest(trustedMaster, trustedSigning, 2));
            auto signature = entry->getFieldVL(sfMasterSignature);
            signature[signature.size() / 2] ^= 0xff;
            entry->setFieldVL(sfMasterSignature, signature);
            OpenView forged{&*validated};
            forged.rawReplace(entry);

            StreamSink sink;
            ManifestCache cache;
            ManifestLookup lookup{beast::Journal{sink}};
            // The lines that log a refusal by ManifestCache::applyManifest.
            auto const refusals = [&sink] {
                auto const text = sink.messages().str();
                std::size_t count = 0;
                for (auto at = text.find(" invalid"); at != std::string::npos;
                     at = text.find(" invalid", at + 1))
                    ++count;
                return count;
            };

            BEAST_EXPECT(!lookUp(
                env,
                lookup,
                trustedSigning.reference,
                std::make_shared<ReadRecordingView const>(forged),
                cache));
            BEAST_EXPECT(!cache.getSequence(trustedMaster.reference));
            BEAST_EXPECTS(refusals() == 1, std::to_string(refusals()));

            auto const next =
                std::make_shared<ReadRecordingView const>(forged, validated->header().seq + 1);
            BEAST_EXPECT(!lookUp(env, lookup, trustedSigning.reference, next, cache));
            BEAST_EXPECT(next->wasRead(keylet::manifest(trustedMaster.reference)));
            BEAST_EXPECTS(refusals() == 1, std::to_string(refusals()));
        }

        // The negative cache holds at most kMissLimit references.
        {
            ManifestCache cache;
            ManifestLookup lookup{env.journal};
            auto const reference = [](std::size_t i) {
                Blob bytes(pq::kValidatorReferenceBytes);
                bytes[0] = pq::kValidatorReferencePrefix;
                auto const hash = sha512Half(i);
                std::copy(hash.begin(), hash.end(), bytes.begin() + 1);
                return PublicKey(makeSlice(bytes));
            };
            // The first miss adds the job; a miss is recorded once the job has run.
            std::ignore =
                lookup.keyFromLedger(reference(0), validated, cache, validators, jobQueue);
            jobQueue.rendezvous();
            BEAST_EXPECT(lookup.missCount() == 0);
            for (std::size_t i = 0; i < ManifestLookup::kMissLimit; ++i)
            {
                std::ignore =
                    lookup.keyFromLedger(reference(i), validated, cache, validators, jobQueue);
            }
            BEAST_EXPECT(lookup.missCount() == ManifestLookup::kMissLimit);
            std::ignore = lookup.keyFromLedger(
                reference(ManifestLookup::kMissLimit), validated, cache, validators, jobQueue);
            BEAST_EXPECT(lookup.missCount() == 1);
        }
    }

    void
    testManifestLookupRotation()
    {
        testcase("ManifestLookup follows a rotation and a revocation on the ledger");
        jtx::Env env{*this, manifestConfig(), uovFeatures(true)};
        auto const master = jtx::randomUOVValidatorKey();
        auto const first = jtx::randomUOVValidatorKey();
        auto const second = jtx::randomUOVValidatorKey();
        fundMasterAccount(env, master.reference);
        trust(env, master.reference);
        auto const& validators = env.app().getValidators();

        ManifestCache cache;
        ManifestLookup lookup{env.journal};
        auto const keyForm = [&](jtx::UOVValidatorKey const& signing) {
            return lookUp(
                env,
                lookup,
                signing.reference,
                env.app().getLedgerMaster().getValidatedLedger(),
                cache);
        };

        BEAST_EXPECT(publish(env, jtx::uovMasterManifest(master, first, 1)) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(keyForm(first));

        BEAST_EXPECT(publish(env, jtx::uovMasterManifest(master, second, 2)) == "tesSUCCESS");
        env.close();
        BEAST_EXPECT(keyForm(second));
        BEAST_EXPECT(!keyForm(first));

        // The lookup reads the ledger only on a miss. A revocation reaches the server's cache when
        // the next round applies the trusted manifests of the ledger it builds on; trust in the
        // master key then ends, and no key form is found for its signing reference.
        BEAST_EXPECT(publish(env, jtx::uovMasterRevocation(master)) == "tesSUCCESS");
        env.close();
        env.close();
        auto& manifests = env.app().getValidatorManifests();
        BEAST_EXPECT(manifests.revoked(master.reference));
        BEAST_EXPECT(!validators.trusted(master.reference));
        BEAST_EXPECT(!lookUp(
            env,
            lookup,
            second.reference,
            env.app().getLedgerMaster().getValidatedLedger(),
            manifests));
    }

    void
    testManifestLookupGate()
    {
        testcase("ManifestLookup reads nothing without OnChainManifests or QuantumUOV");
        for (auto const feature : {featureOnChainManifests, featureQuantumUOV})
        {
            jtx::Env env{*this, manifestConfig(), jtx::testableAmendments() - feature};
            auto const master = jtx::randomUOVValidatorKey();
            trust(env, master.reference);
            env.close();
            auto const validated = env.app().getLedgerMaster().getValidatedLedger();
            if (!BEAST_EXPECT(validated))
                return;

            ManifestCache cache;
            ManifestLookup lookup{env.journal};
            auto const view = std::make_shared<ReadRecordingView const>(*validated);
            BEAST_EXPECT(!lookUp(env, lookup, jtx::randomUOVValidatorKey().reference, view, cache));
            BEAST_EXPECT(view->readCount() == 0);
            BEAST_EXPECT(lookup.missCount() == 0);
        }
    }

public:
    void
    run() override
    {
        testUOVProposalShape();
        testUOVManifests();
        testUOVMasterManifest();
        testUOVValidation();
        testUOVProposal();
        testUOVSquelch();
        testManifestsSplit();
        testUovListKeptUncharged();
        testManifestsReceiveBound();
        testUovManifestCost();
        testClusterUovProposal();
        testUovMasterKeyCached();
        testManifestGossipOff();
        testLedgerKeyForm();
        testLedgerKeyFormBeforePublication();
        testManifestLookup();
        testManifestLookupRotation();
        testManifestLookupGate();
    }
};

BEAST_DEFINE_TESTSUITE(UOVPeerGate, overlay, xrpl);

}  // namespace xrpl::test
