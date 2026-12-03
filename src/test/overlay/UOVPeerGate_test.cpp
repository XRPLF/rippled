#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Slot.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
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
    testSocketBuffers()
    {
        testcase("Peer raises its socket buffers");
        using boost::asio::socket_base;
        jtx::Env env{*this};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        constexpr int kMiB = 1024 * 1024;

        // What the system gives a socket that asks for 1 MiB: at least 1 MiB, unless the
        // system caps it, as Linux does at net.core.rmem_max and net.core.wmem_max.
        CapturePeer::SocketType control(env.app().getIOContext());
        control.open(boost::asio::ip::tcp::v4());
        control.set_option(socket_base::receive_buffer_size(kMiB));
        control.set_option(socket_base::send_buffer_size(kMiB));
        socket_base::receive_buffer_size receiveGranted;
        socket_base::send_buffer_size sendGranted;
        control.get_option(receiveGranted);
        control.get_option(sendGranted);

        auto const expectBuffers = [&](CapturePeer::SocketType const& socket, char const* way) {
            socket_base::receive_buffer_size receive;
            socket_base::send_buffer_size send;
            socket.get_option(receive);
            socket.get_option(send);
            BEAST_EXPECTS(
                receive.value() >= std::min(kMiB, receiveGranted.value()),
                std::string(way) + " receive buffer " + std::to_string(receive.value()));
            BEAST_EXPECTS(
                send.value() >= std::min(kMiB, sendGranted.value()),
                std::string(way) + " send buffer " + std::to_string(send.value()));
        };
        auto const openStream = [&env] {
            CapturePeer::SocketType socket(env.app().getIOContext());
            socket.open(boost::asio::ip::tcp::v4());
            return std::make_unique<CapturePeer::StreamType>(
                std::move(socket), detail::capturePeerSslContext());
        };

        // Inbound.
        {
            auto stream = openStream();
            auto const& opened = stream->next_layer().socket();
            beast::ip::Endpoint const local(
                boost::asio::ip::make_address("172.1.1.1"), detail::kCapturePeerPort);
            auto const remote = detail::nextCapturePeerRemote();
            auto const consumer = overlay.resourceManager().newInboundEndpoint(remote);
            auto [slot, _] = overlay.peerFinder().newInboundSlot(local, remote);
            if (!BEAST_EXPECT(slot))
                return;
            auto const peer = std::make_shared<CapturePeer>(
                env.app(),
                detail::nextCapturePeerId(),
                slot,
                HttpRequestType{},
                randomKeyPair(KeyType::Secp256k1).first,
                newestSupportedProtocolVersion(),
                consumer,
                std::move(stream),
                overlay);
            overlay.addActive(peer);
            expectBuffers(opened, "inbound");
        }

        // Outbound.
        {
            auto stream = openStream();
            auto const& opened = stream->next_layer().socket();
            auto const remote = detail::nextCapturePeerRemote();
            auto const usage = overlay.resourceManager().newOutboundEndpoint(remote);
            auto [slot, _] = overlay.peerFinder().newOutboundSlot(remote);
            if (!BEAST_EXPECT(slot))
                return;
            std::vector<std::uint8_t> const nothing;
            auto const peer = std::make_shared<PeerImp>(
                env.app(),
                std::move(stream),
                boost::asio::buffer(nothing),
                std::move(slot),
                HttpResponseType{},
                usage,
                randomKeyPair(KeyType::Secp256k1).first,
                newestSupportedProtocolVersion(),
                detail::nextCapturePeerId(),
                overlay);
            overlay.addActive(peer);
            expectBuffers(opened, "outbound");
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
        testSocketBuffers();
        testManifestsSplit();
    }
};

BEAST_DEFINE_TESTSUITE(UOVPeerGate, overlay, xrpl);

}  // namespace xrpl::test
