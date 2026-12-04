#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Slot.h>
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
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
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
    }
};

BEAST_DEFINE_TESTSUITE(UOVPeerGate, overlay, xrpl);

}  // namespace xrpl::test
