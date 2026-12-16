#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/jtx/pay.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/peerfinder/Slot.h>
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
#include <xrpl/rdb/DatabaseCon.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/Wallet.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>

#include <xrpl.pb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xrpl::test {

// Proposals, validations and manifests that carry a Dilithium key are dropped while featureQuantum
// is disabled in the validated ledger.
class QuantumPeerGate_test : public beast::unit_test::Suite
{
    // An outbound PeerImp whose run() does nothing, so it stays registered on an unconnected
    // socket.
    class OutboundPeer : public PeerImp
    {
    public:
        OutboundPeer(
            Application& app,
            std::unique_ptr<CapturePeer::StreamType> streamPtr,
            std::shared_ptr<peer_finder::Slot> slot,
            resource::Consumer usage,
            PublicKey const& publicKey,
            OverlayImpl& overlay)
            : PeerImp(
                  app,
                  std::move(streamPtr),
                  boost::asio::const_buffer{},
                  std::move(slot),
                  HttpResponseType{},
                  usage,
                  publicKey,
                  newestSupportedProtocolVersion(),
                  detail::nextCapturePeerId(),
                  overlay)
        {
        }

        void
        run() override
        {
        }
    };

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
    features(bool quantum)
    {
        auto const all = jtx::testableAmendments();
        return quantum ? all : all - featureQuantum;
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
        std::unordered_set<UInt256, beast::Uhash<>> const quantumSet{featureQuantum};
        Rules const off{none};
        Rules const on{quantumSet};

        auto const secp = randomKeyPair(KeyType::Secp256k1).first;
        auto const dil = randomKeyPair(KeyType::Dilithium).first;
        auto const ed = randomKeyPair(KeyType::Ed25519).first;
        std::string const s64(64, 'x'), s72(72, 'x'), s73(73, 'x'), s2419(2419, 'x'),
            s2420(2420, 'x'), s2421(2421, 'x');

        BEAST_EXPECT(xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s64), off));
        BEAST_EXPECT(xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s72), off));
        BEAST_EXPECT(
            !xrpl::detail::proposalKeyAndSignatureValid(secp.slice(), makeSlice(s73), off));
        BEAST_EXPECT(xrpl::detail::proposalKeyAndSignatureValid(dil.slice(), makeSlice(s2420), on));
        BEAST_EXPECT(
            !xrpl::detail::proposalKeyAndSignatureValid(dil.slice(), makeSlice(s2420), off));
        // A Dilithium signature is exactly 2420 bytes: the row's minSignatureSize and
        // maxSignatureSize.
        BEAST_EXPECT(!xrpl::detail::proposalKeyAndSignatureValid(dil.slice(), makeSlice(s64), on));
        BEAST_EXPECT(
            !xrpl::detail::proposalKeyAndSignatureValid(dil.slice(), makeSlice(s2419), on));
        BEAST_EXPECT(
            !xrpl::detail::proposalKeyAndSignatureValid(dil.slice(), makeSlice(s2421), on));
        BEAST_EXPECT(!xrpl::detail::proposalKeyAndSignatureValid(ed.slice(), makeSlice(s64), on));
    }

    void
    testProposal()
    {
        testcase("Dilithium proposal");
        for (bool const quantum : {false, true})
        {
            jtx::Env env{*this, features(quantum)};
            auto const peer = createPeer(env);

            auto const keys = randomKeyPair(KeyType::Dilithium);
            UInt256 const proposeHash{1};
            UInt256 const prevLedger{2};
            NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
            std::string const sig(2420, 'x');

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
            BEAST_EXPECT(suppressed(env, key) == quantum);
        }
    }

    void
    testValidation()
    {
        testcase("Dilithium validation");
        for (bool const quantum : {false, true})
        {
            jtx::Env env{*this, features(quantum)};
            auto const peer = createPeer(env);

            auto const keys = randomKeyPair(KeyType::Dilithium);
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

            // Copies are found before the parse, so the key is held either way. The validation is
            // charged when featureQuantum is not enabled.
            BEAST_EXPECT(suppressed(env, validationUniqueId(s.slice())));
            BEAST_EXPECT(
                peer->feeCharge() ==
                (quantum ? resource::kFeeTrivialPeer : resource::kFeeInvalidData));
        }
    }

    void
    testManifests()
    {
        testcase("Manifests with Dilithium keys");
        for (bool const quantum : {false, true})
        {
            jtx::Env env{*this, features(quantum)};
            auto const peer = createPeer(env);
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            auto const& manifests = env.app().getValidatorManifests();

            auto const send = [&](std::string const& manifest) {
                auto const m = std::make_shared<protocol::TMManifests>();
                m->add_list()->set_stobject(manifest);
                // The overlay queues the message and a job applies it.
                overlay.enqueueManifests(m, peer, m->SpaceUsedLong());
                env.app().getJobQueue().rendezvous();
            };

            // a secp256k1 master key with a Dilithium signing key
            auto const secpMaster = randomKeyPair(KeyType::Secp256k1);
            auto const dilSigning = randomKeyPair(KeyType::Dilithium);
            send(manifestString(secpMaster, dilSigning, 1));
            BEAST_EXPECT(
                (manifests.getSigningKey(secpMaster.first) == dilSigning.first) == quantum);

            // a Dilithium master key with a secp256k1 signing key
            auto const dilMaster = randomKeyPair(KeyType::Dilithium);
            auto const secpSigning = randomKeyPair(KeyType::Secp256k1);
            send(manifestString(dilMaster, secpSigning, 1));
            BEAST_EXPECT(
                (manifests.getSigningKey(dilMaster.first) == secpSigning.first) == quantum);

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
        testcase("Validator list signed by a Dilithium publisher key");
        using namespace std::chrono_literals;
        for (bool const quantum : {false, true})
        {
            auto const publisher = randomKeyPair(KeyType::Secp256k1);
            auto const publisherSigning = randomKeyPair(KeyType::Dilithium);
            auto const validator = randomKeyPair(KeyType::Secp256k1).first;
            jtx::Env env{
                *this,
                jtx::envconfig([&publisher](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidatorListKeys).append(strHex(publisher.first));
                    return cfg;
                }),
                features(quantum)};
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

            BEAST_EXPECT(env.app().getValidators().listed(validator) == quantum);
        }
    }

    void
    testSocketBuffers()
    {
        testcase("Peer raises its socket buffers");
        jtx::Env env{*this};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());

        CapturePeer::SocketType socket(env.app().getIOContext());
        socket.open(boost::asio::ip::tcp::v4());
        boost::asio::socket_base::receive_buffer_size receiveBefore;
        boost::asio::socket_base::send_buffer_size sendBefore;
        socket.get_option(receiveBefore);
        socket.get_option(sendBefore);

        auto stream = std::make_unique<CapturePeer::StreamType>(
            std::move(socket), detail::capturePeerSslContext());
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

        boost::asio::socket_base::receive_buffer_size receiveAfter;
        boost::asio::socket_base::send_buffer_size sendAfter;
        opened.get_option(receiveAfter);
        opened.get_option(sendAfter);
        BEAST_EXPECT(receiveAfter.value() >= receiveBefore.value());
        BEAST_EXPECT(sendAfter.value() >= sendBefore.value());
    }

    void
    testOutboundSocketBuffers()
    {
        testcase("Outbound peer raises its socket buffers");
        jtx::Env env{*this};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());

        CapturePeer::SocketType socket(env.app().getIOContext());
        socket.open(boost::asio::ip::tcp::v4());
        boost::asio::socket_base::receive_buffer_size receiveBefore;
        boost::asio::socket_base::send_buffer_size sendBefore;
        socket.get_option(receiveBefore);
        socket.get_option(sendBefore);

        auto stream = std::make_unique<CapturePeer::StreamType>(
            std::move(socket), detail::capturePeerSslContext());
        auto const& opened = stream->next_layer().socket();
        auto const remote = detail::nextCapturePeerRemote();
        auto [slot, _] = overlay.peerFinder().newOutboundSlot(remote);
        if (!BEAST_EXPECT(slot))
            return;
        auto const peer = std::make_shared<OutboundPeer>(
            env.app(),
            std::move(stream),
            std::move(slot),
            overlay.resourceManager().newOutboundEndpoint(remote),
            randomKeyPair(KeyType::Secp256k1).first,
            overlay);
        overlay.addActive(peer);

        // The host caps the size (net.core.rmem_max), so the test asserts growth, not 1 MiB. A
        // buffer that already holds the 1 MiB PeerImp asks for, as on the macOS CI runner, keeps
        // its size.
        constexpr int kRequested = 1024 * 1024;
        auto const raised = [](int before, int after) {
            return before >= kRequested ? after >= before : after > before;
        };
        boost::asio::socket_base::receive_buffer_size receiveAfter;
        boost::asio::socket_base::send_buffer_size sendAfter;
        opened.get_option(receiveAfter);
        opened.get_option(sendAfter);
        BEAST_EXPECTS(
            raised(receiveBefore.value(), receiveAfter.value()),
            std::to_string(receiveBefore.value()) + " -> " + std::to_string(receiveAfter.value()));
        BEAST_EXPECTS(
            raised(sendBefore.value(), sendAfter.value()),
            std::to_string(sendBefore.value()) + " -> " + std::to_string(sendAfter.value()));
    }

    // A Dilithium transaction a peer relays while featureQuantum is disabled is not marked BAD, so
    // the same transaction applies once the amendment is enabled. A cluster peer's transaction
    // skips the relay's signature check and is judged by NetworkOPs' instead.
    void
    testRelayedTransaction(bool fromCluster)
    {
        using namespace jtx;
        testcase(
            fromCluster ? "Dilithium transaction from a cluster peer"
                        : "Dilithium transaction from a peer");

        Env env{*this, features(false)};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(1000), noripple(alice), bob);
        env.close();

        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        if (fromCluster)
            BEAST_EXPECT(env.app().getCluster().update(nodeKey, "quantum-peer"));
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

        env.enableFeature(featureQuantum);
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
        testcase("Stored Dilithium manifest");
        jtx::Env const env{*this};
        DatabaseCon::Setup setup;
        setup.dataDir = std::filesystem::temp_directory_path() / "quantum_peer_gate_manifests";
        std::filesystem::create_directories(setup.dataDir);
        std::string const dbName = "StoredManifest.sqlite";
        auto dbCon = makeTestWalletDB(setup, dbName, env.journal);

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = randomKeyPair(KeyType::Dilithium);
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
        std::unordered_set<UInt256, beast::Uhash<>> const quantumSet{featureQuantum};
        for (bool const quantum : {false, true})
        {
            ManifestCache loaded;
            loaded.load(*dbCon, "ValidatorManifests", Rules{quantum ? quantumSet : none});
            BEAST_EXPECTS(
                (loaded.getSigningKey(master.first) == signing.first) == quantum,
                quantum ? "with Quantum" : "without Quantum");
        }

        dbCon.reset();
        std::filesystem::remove_all(setup.dataDir);
    }

    // A proposal by `keys` that names its key by `nodePubKey`, and the suppression ID that a server
    // computes for it from the signing key.
    struct SignedProposal
    {
        std::shared_ptr<protocol::TMProposeSet> message;
        UInt256 suppression;
    };

    static SignedProposal
    signedProposal(
        jtx::Env& env,
        std::pair<PublicKey, SecretKey> const& keys,
        PublicKey const& nodePubKey,
        std::uint32_t proposeSeq)
    {
        auto const closeTime = env.app().getTimeKeeper().closeTime();
        RCLCxPeerPos::Proposal const position{
            UInt256{2}, proposeSeq, UInt256{1}, closeTime, closeTime, calcNodeID(keys.first)};
        auto const sig = signDigest(keys.first, keys.second, position.signingHash());

        auto const m = std::make_shared<protocol::TMProposeSet>();
        m->set_proposeseq(position.proposeSeq());
        m->set_currenttxhash(position.position().data(), position.position().size());
        m->set_previousledger(position.prevLedger().data(), position.prevLedger().size());
        m->set_nodepubkey(nodePubKey.data(), nodePubKey.size());
        m->set_closetime(position.closeTime().time_since_epoch().count());
        m->set_signature(sig.data(), sig.size());

        auto const suppression = proposalUniqueId(
            position.position(),
            position.prevLedger(),
            position.proposeSeq(),
            position.closeTime(),
            keys.first.slice(),
            Slice{sig.data(), sig.size()});
        return {.message = m, .suppression = suppression};
    }

    // A validation of ledger `seq` by `keys` that names its key by `reference` when one is given,
    // and the suppression ID of its bytes.
    struct SignedValidation
    {
        std::shared_ptr<protocol::TMValidation> message;
        UInt256 suppression;
    };

    static SignedValidation
    signedValidation(
        jtx::Env& env,
        std::pair<PublicKey, SecretKey> const& keys,
        std::optional<PublicKey> const& reference,
        std::uint32_t seq)
    {
        STValidation const val{
            env.app().getTimeKeeper().closeTime(),
            keys.first,
            keys.second,
            calcNodeID(keys.first),
            [seq](STValidation& v) {
                v.setFieldU32(sfLedgerSequence, seq);
                v.setFieldH256(sfLedgerHash, UInt256{seq});
            },
            reference};
        auto const blob = val.getSerialized();

        auto const m = std::make_shared<protocol::TMValidation>();
        m->set_validation(blob.data(), blob.size());
        return {.message = m, .suppression = validationUniqueId(makeSlice(blob))};
    }

    // The payloads of the messages of `type` sent to `peer`, in order.
    static std::vector<std::string>
    sentPayloads(CapturePeer const& peer, int type)
    {
        constexpr std::size_t kHeaderBytes = 6;
        std::vector<std::string> payloads;
        for (auto const& m : peer.sent())
        {
            auto const& buffer = m->getBuffer(compression::Compressed::Off);
            if (buffer.size() >= kHeaderBytes && ((buffer[4] << 8) | buffer[5]) == type)
            {
                payloads.emplace_back(
                    reinterpret_cast<char const*>(buffer.data() + kHeaderBytes),
                    buffer.size() - kHeaderBytes);
            }
        }
        return payloads;
    }

    // The peer was charged nothing: neither by a handler nor by a job it added.
    void
    expectNoCharge(jtx::Env& env, CapturePeer const& peer)
    {
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(peer.feeCharge() == resource::kFeeTrivialPeer);
        BEAST_EXPECTS(peer.charges().empty(), std::to_string(peer.charges().size()));
    }

    // A proposal and a validation that name `signing` by its reference, which `manifests` resolves,
    // are handled as ones that carry the key: they reach the suppression step and verify.
    void
    expectReferenceAccepted(
        jtx::Env& env,
        std::pair<PublicKey, SecretKey> const& signing,
        PublicKey const& reference)
    {
        auto const peer = createPeer(env);

        auto const proposal = signedProposal(env, signing, reference, 1);
        peer->onMessage(proposal.message);
        BEAST_EXPECT(suppressed(env, proposal.suppression));

        auto const validation = signedValidation(env, signing, reference, 5);
        peer->onMessage(validation.message);
        BEAST_EXPECT(suppressed(env, validation.suppression));

        expectNoCharge(env, *peer);
    }

    void
    testReferenceFromGossip()
    {
        testcase("Validator reference resolved from a gossiped manifest");
        // Untrusted proposals are relayed, so the test sees whether each message is relayed.
        jtx::Env env{*this, jtx::envconfig([](std::unique_ptr<Config> cfg) {
                         cfg->relayUntrustedProposals = 1;
                         return cfg;
                     })};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const& manifests = env.app().getValidatorManifests();

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = randomKeyPair(KeyType::Dilithium);
        auto const reference = validatorReference(signing.first);
        if (!BEAST_EXPECT(reference))
            return;
        // NOLINTBEGIN(bugprone-unchecked-optional-access) BEAST_EXPECT checked it

        // Before the manifest arrives the reference names no key: the proposal is dropped before
        // the suppression step, the validation after it, the peer is not charged, and neither is
        // relayed.
        auto const early = signedValidation(env, signing, reference, 3);
        {
            auto const observer = createPeer(env);
            auto const peer = createPeer(env);
            auto const proposal = signedProposal(env, signing, *reference, 0);
            peer->onMessage(proposal.message);
            BEAST_EXPECT(!suppressed(env, proposal.suppression));

            // Copies of a validation are found before the parse, so its key is held.
            auto const validation = signedValidation(env, signing, reference, 4);
            peer->onMessage(validation.message);
            BEAST_EXPECT(suppressed(env, validation.suppression));
            peer->onMessage(early.message);

            expectNoCharge(env, *peer);
            BEAST_EXPECT(sentPayloads(*observer, protocol::mtPROPOSE_LEDGER).empty());
            BEAST_EXPECT(sentPayloads(*observer, protocol::mtVALIDATION).empty());
        }

        auto const m = std::make_shared<protocol::TMManifests>();
        m->add_list()->set_stobject(manifestString(master, signing, 1));
        // The overlay queues the message and a job applies it.
        auto const sender = createPeer(env);
        overlay.enqueueManifests(m, sender, m->SpaceUsedLong());
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(manifests.getSigningKeyForm(*reference) == signing.first);

        // A copy of a validation that came before the manifest is parsed again and relayed.
        {
            auto const observer = createPeer(env);
            auto const peer = createPeer(env);
            peer->onMessage(early.message);
            expectNoCharge(env, *peer);
            auto const validations = sentPayloads(*observer, protocol::mtVALIDATION);
            BEAST_EXPECTS(validations.size() == 1, std::to_string(validations.size()));
        }

        // Resolved, the same messages are relayed with the reference they came with.
        {
            auto const observer = createPeer(env);
            expectReferenceAccepted(env, signing, *reference);
            auto const proposals = sentPayloads(*observer, protocol::mtPROPOSE_LEDGER);
            auto const validations = sentPayloads(*observer, protocol::mtVALIDATION);
            BEAST_EXPECTS(proposals.size() == 1, std::to_string(proposals.size()));
            BEAST_EXPECTS(validations.size() == 1, std::to_string(validations.size()));
            protocol::TMProposeSet relayed;
            if (!proposals.empty() && BEAST_EXPECT(relayed.ParseFromString(proposals.front())))
                BEAST_EXPECT(makeSlice(relayed.nodepubkey()) == reference->slice());
        }

        // The full key is still accepted.
        {
            auto const peer = createPeer(env);
            auto const proposal = signedProposal(env, signing, signing.first, 2);
            peer->onMessage(proposal.message);
            BEAST_EXPECT(suppressed(env, proposal.suppression));

            auto const validation = signedValidation(env, signing, std::nullopt, 6);
            peer->onMessage(validation.message);
            BEAST_EXPECT(suppressed(env, validation.suppression));

            expectNoCharge(env, *peer);
        }
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    static std::unique_ptr<Config>
    manifestConfig()
    {
        return jtx::envconfig([](std::unique_ptr<Config> cfg) {
            return jtx::networkID(std::move(cfg), jtx::kManifestTestNetworkID);
        });
    }

    void
    testReferenceFromLedger()
    {
        testcase("Validator reference resolved from a ledger manifest");
        using namespace jtx;
        Env env{*this, manifestConfig()};
        auto& manifests = env.app().getValidatorManifests();

        Account const master{"referenceMaster"};
        Account const signing{"referenceSigning", KeyType::Dilithium};
        auto const reference = validatorReference(signing.pk());
        if (!BEAST_EXPECT(reference))
            return;
        // NOLINTBEGIN(bugprone-unchecked-optional-access) BEAST_EXPECT checked it

        env.fund(XRP(1000), master);
        env.close();
        auto const result = submitManifest(env, makeManifest(master, signing, 1));
        BEAST_EXPECTS(
            result[jss::engine_result] == "tesSUCCESS", result[jss::engine_result].asString());
        env.close();
        BEAST_EXPECT(!manifests.getSigningKeyForm(*reference));

        // The round-start load of the trusted masters' ledger manifests.
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto const loaded = applyLedgerManifests(manifests, *validated, {master.pk()});
        BEAST_EXPECT(loaded.accepted == 1);
        BEAST_EXPECT(manifests.getSigningKeyForm(*reference) == signing.pk());

        expectReferenceAccepted(env, {signing.pk(), signing.sk()}, *reference);
        // NOLINTEND(bugprone-unchecked-optional-access)
    }

    // A server sends its validator reference once the last validated ledger stores the manifest of
    // its current signing key.
    void
    testSendingCondition()
    {
        testcase("Validator reference sent after the manifest is validated");
        using namespace jtx;
        Env env{*this, manifestConfig()};

        Account const master{"sendingMaster"};
        Account const signing{"sendingSigning", KeyType::Dilithium};
        Account const nextSigning{"sendingNextSigning", KeyType::Dilithium};
        auto const reference = [&env, &master](Account const& key) {
            auto const validated = env.app().getLedgerMaster().getValidatedLedger();
            if (!validated)
                return std::optional<PublicKey>{};
            return validatorSigningReference(*validated, master.pk(), key.pk());
        };
        auto const publish = [&](Account const& key, std::uint32_t seq) {
            auto const result = submitManifest(env, makeManifest(master, key, seq));
            BEAST_EXPECTS(
                result[jss::engine_result] == "tesSUCCESS", result[jss::engine_result].asString());
        };

        env.fund(XRP(1000), master);
        env.close();
        BEAST_EXPECT(!reference(signing));

        // In the open ledger only.
        publish(signing, 1);
        BEAST_EXPECT(!reference(signing));

        env.close();
        BEAST_EXPECT(reference(signing) == validatorReference(signing.pk()));

        // A manifest with a new signing key moves the reference to that key.
        publish(nextSigning, 2);
        env.close();
        BEAST_EXPECT(!reference(signing));
        BEAST_EXPECT(reference(nextSigning) == validatorReference(nextSigning.pk()));

        // The same ledger read under rules without Quantum or without OnChainManifests gives no
        // reference.
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto const referenceUnder =
            [&](std::unordered_set<UInt256, beast::Uhash<>> const& presets) {
                Rules const rules{presets};
                OpenView const view{kOpenLedger, rules, validated};
                return validatorSigningReference(view, master.pk(), nextSigning.pk());
            };
        auto const& features = env.app().config().features;
        BEAST_EXPECT(referenceUnder(features) == validatorReference(nextSigning.pk()));
        for (auto const& feature : {featureQuantum, featureOnChainManifests})
        {
            auto without = features;
            without.erase(feature);
            BEAST_EXPECT(!referenceUnder(without));
        }
    }

    // A validator's own proposals and validations carry its signing key until the last validated
    // ledger holds its manifest, and its validator reference after.
    void
    testConsensusSendsReference()
    {
        testcase("Consensus sends the validator reference once the manifest is validated");
        using namespace jtx;

        Account const master{"consensusMaster"};
        Account const signing{"consensusSigning", KeyType::Dilithium};
        auto const manifest = makeManifest(master, signing, 1);
        auto const reference = validatorReference(signing.pk());
        if (!BEAST_EXPECT(reference))
            return;

        Env env{*this, envconfig([&manifest, &signing](std::unique_ptr<Config> cfg) {
                    cfg = networkID(std::move(cfg), kManifestTestNetworkID);
                    json::Value token;
                    token["manifest"] = base64Encode(manifest);
                    token["validation_secret_key"] =
                        strHex(Slice{signing.sk().data(), signing.sk().size()});
                    cfg->section(Sections::kValidatorToken).append(base64Encode(to_string(token)));
                    cfg->section(Sections::kValidatorKeyType).append("dilithium");
                    return cfg;
                })};
        auto const peer = createPeer(env);

        // The key that the last proposal and the last validation sent to `peer` name.
        auto const sentKeys = [&peer] {
            std::pair<Blob, Blob> keys;
            auto const proposals = sentPayloads(*peer, protocol::mtPROPOSE_LEDGER);
            protocol::TMProposeSet proposal;
            if (!proposals.empty() && proposal.ParseFromString(proposals.back()))
                keys.first = Blob(proposal.nodepubkey().begin(), proposal.nodepubkey().end());
            auto const validations = sentPayloads(*peer, protocol::mtVALIDATION);
            protocol::TMValidation validation;
            if (!validations.empty() && validation.ParseFromString(validations.back()))
            {
                SerialIter sit{makeSlice(validation.validation())};
                STObject const object{sit, sfValidation};
                keys.second = object.getFieldVL(sfSigningPubKey);
            }
            return keys;
        };
        Blob const fullKey(signing.pk().begin(), signing.pk().end());
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access) BEAST_EXPECT checked it
        Blob const referenceKey(reference->begin(), reference->end());

        env.fund(XRP(1000), master);
        env.close();
        BEAST_EXPECT(sentKeys() == std::make_pair(fullKey, fullKey));

        auto const result = submitManifest(env, manifest);
        BEAST_EXPECTS(
            result[jss::engine_result] == "tesSUCCESS", result[jss::engine_result].asString());
        env.close();
        env.close();
        BEAST_EXPECT(sentKeys() == std::make_pair(referenceKey, referenceKey));
    }

    void
    testReferenceSize()
    {
        testcase("A proposal with a validator reference is shorter");
        jtx::Env env{*this};
        auto const signing = randomKeyPair(KeyType::Dilithium);
        auto const reference = validatorReference(signing.first);
        if (!BEAST_EXPECT(reference))
            return;

        auto const full = signedProposal(env, signing, signing.first, 0).message->ByteSizeLong();
        auto const byReference =
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) BEAST_EXPECT checked it
            signedProposal(env, signing, *reference, 0).message->ByteSizeLong();
        // 1,312 key bytes and a 2-byte length prefix against 33 bytes and a 1-byte prefix.
        BEAST_EXPECTS(full - byReference == 1'280, std::to_string(full - byReference));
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
        testSocketBuffers();
        testOutboundSocketBuffers();
        testRelayedTransaction(false);
        testRelayedTransaction(true);
        testStoredManifest();
        testReferenceFromGossip();
        testReferenceFromLedger();
        testSendingCondition();
        testConsensusSendsReference();
        testReferenceSize();
    }
};

BEAST_DEFINE_TESTSUITE(QuantumPeerGate, overlay, xrpl);

}  // namespace xrpl::test
