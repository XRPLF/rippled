#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/overlay/CapturePeer.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/Slot.h>
#include <xrpld/overlay/detail/ManifestLookup.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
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
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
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

// A server accepts proposals, validations, manifests and squelches that carry a uov key with and
// without featureQuantumUOV. It sends a squelch by reference and a manifest with a uov key only
// while featureQuantumUOV is in the validated ledger.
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

    // The uov key of one of two fixed seeds, made once for the suite: a uov key is slow to make.
    static jtx::UOVValidatorKey const&
    fixedKey(std::size_t index)
    {
        static auto const make = [](std::string_view seedHex) {
            auto const seed = strUnHex(seedHex);
            if (!seed)
                Throw<std::runtime_error>("fixedKey: the seed is not hex");
            return jtx::uovValidatorKey(SecretKey{makeSlice(*seed)});
        };
        static std::array<jtx::UOVValidatorKey, 2> const kKeys{
            make("000102030405060708090A0B0C0D0E0F101112131415161718191A1B1C1D1E1F"),
            make("FFFEFDFCFBFAF9F8F7F6F5F4F3F2F1F0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1E0"),
        };
        return kKeys.at(index);
    }

    // A validator reference that names no key: the prefix byte, then a hash of `i`.
    static PublicKey
    unknownReference(std::size_t i)
    {
        Blob bytes(pq::kValidatorReferenceBytes);
        bytes[0] = pq::kValidatorReferencePrefix;
        auto const hash = sha512Half(i);
        std::copy(hash.begin(), hash.end(), bytes.begin() + 1);
        return PublicKey(makeSlice(bytes));
    }

    // The TMManifests that `message` carries.
    static std::optional<protocol::TMManifests>
    manifestsOf(std::shared_ptr<Message> const& message)
    {
        auto const& buffer = message->getBuffer(compression::Compressed::Off);
        if (buffer.size() < compression::kHeaderBytes)
            return std::nullopt;
        protocol::TMManifests manifests;
        if (!manifests.ParseFromArray(
                buffer.data() + compression::kHeaderBytes,
                static_cast<int>(buffer.size() - compression::kHeaderBytes)))
            return std::nullopt;
        return manifests;
    }

    // Whether `manifests` holds an entry with the bytes of `manifest`.
    static bool
    holds(protocol::TMManifests const& manifests, std::string const& manifest)
    {
        return std::ranges::any_of(
            manifests.list(), [&manifest](auto const& e) { return e.stobject() == manifest; });
    }

    // Whether `peer` was sent a TMManifests that holds the bytes of `manifest`.
    static bool
    sentManifest(CapturePeer const& peer, std::string const& manifest)
    {
        return std::ranges::any_of(peer.sent(), [&manifest](auto const& m) {
            auto const manifests = manifestsOf(m);
            return manifests && holds(*manifests, manifest);
        });
    }

    // A server that keeps at most 50 untrusted manifests and lists `trusted` in [validators].
    static std::unique_ptr<Config>
    cappedConfig(PublicKey const& trusted)
    {
        return jtx::envconfig([&trusted](std::unique_ptr<Config> cfg) {
            cfg->maxUntrustedCount = 50;
            cfg->section(Sections::kValidators).append(toBase58(TokenType::NodePublic, trusted));
            return cfg;
        });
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
        auto const secp = randomKeyPair(KeyType::Secp256k1).first;
        auto const ed = randomKeyPair(KeyType::Ed25519).first;
        auto const reference = jtx::randomUOVValidatorKey().reference;
        auto const accountReference = pq::makeReference(calcAccountID(reference));
        std::string const s64(64, 'x'), s72(72, 'x'), s73(73, 'x'), s134(134, 'x'), s135(135, 'x'),
            s136(136, 'x');
        // Under rules with no amendment: a uov key is accepted in every state.
        std::unordered_set<uint256, beast::Uhash<>> const noPresets{};
        Rules const noRules{noPresets};
        auto const valid = [&noRules](Slice const& key, std::string const& sig) {
            return xrpl::detail::proposalKeyAndSignatureValid(key, makeSlice(sig), noRules);
        };

        // A secp256k1 key, with a signature of 64 to 72 bytes.
        BEAST_EXPECT(!valid(secp.slice(), s135));
        BEAST_EXPECT(valid(secp.slice(), s64));
        BEAST_EXPECT(valid(secp.slice(), s72));
        BEAST_EXPECT(!valid(secp.slice(), s73));

        // An Ed25519 key signs no proposal.
        BEAST_EXPECT(!valid(ed.slice(), s64));
        BEAST_EXPECT(!valid(ed.slice(), s135));

        // A validator reference, with a signature of exactly 135 bytes.
        BEAST_EXPECT(valid(reference.slice(), s135));
        BEAST_EXPECT(!valid(reference.slice(), s134));
        BEAST_EXPECT(!valid(reference.slice(), s136));
        BEAST_EXPECT(!valid(reference.slice(), s64));

        // An account reference signs no proposal.
        BEAST_EXPECT(!valid(makeSlice(accountReference), s135));
        BEAST_EXPECT(!valid(makeSlice(accountReference), s64));
    }

    void
    testUOVManifests()
    {
        testcase("Manifests with a uov signing key");
        for (bool const uov : {false, true})
        {
            // The Env adds its amendments after its first ledger is validated, so one more
            // is closed.
            jtx::Env env{*this, uovFeatures(uov)};
            env.close();
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
            auto const& manifests = env.app().getValidatorManifests();

            auto const send = [&](std::string const& manifest) {
                auto const m = std::make_shared<protocol::TMManifests>();
                m->add_list()->set_stobject(manifest);
                overlay.onManifests(m, peer);
            };

            // A secp256k1 or Ed25519 master over a uov signing key: applied in both states,
            // and relayed only with featureQuantumUOV.
            for (auto const type : {KeyType::Secp256k1, KeyType::Ed25519})
            {
                auto const master = randomKeyPair(type);
                auto const signing = jtx::randomUOVValidatorKey();
                auto const manifest = jtx::uovValidatorManifest(master, signing, 1);
                send(manifest);
                BEAST_EXPECT(manifests.getSequence(master.first) == 1);
                BEAST_EXPECT(manifests.getSigningKey(master.first) == signing.reference);
                BEAST_EXPECT(sentManifest(*other, manifest) == uov);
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

            // A uov master over a uov signing key, about 93.5 KB: applied in both states,
            // and the validator is known by its reference.
            auto const master = jtx::randomUOVValidatorKey();
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = jtx::uovMasterManifest(master, signing, 1);
            BEAST_EXPECTS(manifest.size() > 93000, std::to_string(manifest.size()));
            send(manifest);
            BEAST_EXPECT(manifests.getSigningKey(master.reference) == signing.reference);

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

        // A current manifest: the validation reaches the HashRouter and is relayed, with and
        // without featureQuantumUOV.
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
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

        // A current manifest: the proposal reaches the HashRouter and is relayed, with and
        // without featureQuantumUOV.
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, relayUntrusted(), uovFeatures(uov)};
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
    }

    void
    testUOVSquelch()
    {
        testcase("Squelch by a uov validator reference");
        auto const signing = jtx::randomUOVValidatorKey();
        auto const accountReference = pq::makeReference(calcAccountID(signing.reference));
        auto const secp = randomKeyPair(KeyType::Secp256k1).first;

        // A reference names a validator only where uov keys are accepted.
        auto const isMasterKey = [](Slice const& key, EnabledAlgorithms enabled) {
            return isKeyAllowed(key, KeyRole::ValidatorMaster, enabled);
        };
        BEAST_EXPECT(isMasterKey(signing.reference.slice(), EnabledAlgorithms::compiled()));
        BEAST_EXPECT(!isMasterKey(signing.reference.slice(), EnabledAlgorithms::alwaysEnabled()));
        BEAST_EXPECT(!isMasterKey(makeSlice(accountReference), EnabledAlgorithms::compiled()));
        BEAST_EXPECT(isMasterKey(secp.slice(), EnabledAlgorithms::alwaysEnabled()));

        // Sending: a reference only with featureQuantumUOV in the validated ledger. The Env
        // adds its amendments after its first ledger is validated, so one more is closed.
        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
            env.close();
            auto const peer = createPeer(env);
            auto const& handler = static_cast<reduce_relay::SquelchHandler const&>(
                dynamic_cast<OverlayImpl&>(env.app().getOverlay()));

            auto const before = peer->sent().size();
            handler.squelch(signing.reference, peer->id(), 300);
            handler.unsquelch(signing.reference, peer->id());
            BEAST_EXPECT(peer->sent().size() == before + (uov ? 2 : 0));

            handler.squelch(secp, peer->id(), 300);
            BEAST_EXPECT(peer->sent().size() == before + (uov ? 3 : 1));

            // A peer id the overlay does not hold: no squelch is sent, for any key.
            auto const unknown = peer->id() + 1;
            auto const sent = peer->sent().size();
            handler.squelch(signing.reference, unknown, 300);
            handler.unsquelch(signing.reference, unknown);
            handler.squelch(secp, unknown, 300);
            handler.unsquelch(secp, unknown);
            BEAST_EXPECTS(peer->sent().size() == sent, std::to_string(peer->sent().size()));
        }
    }

    void
    testSquelchKeyForms()
    {
        testcase("A squelch names a validator by a key or a validator reference");
        auto const reference = fixedKey(0).reference;
        auto const accountReference = pq::makeReference(calcAccountID(reference));

        for (bool const uov : {false, true})
        {
            jtx::Env env{*this, uovFeatures(uov)};
            auto const squelch = [&env](Slice const& validator) {
                auto const peer = createPeer(env);
                auto const m = std::make_shared<protocol::TMSquelch>();
                m->set_squelch(true);
                m->set_validatorpubkey(validator.data(), validator.size());
                m->set_squelchduration(300);
                peer->onMessage(m);
                return peer->feeCharge();
            };

            // A validator reference: no charge.
            auto const byReference = squelch(reference.slice());
            BEAST_EXPECTS(byReference == resource::kFeeTrivialPeer, byReference.label());

            // A 21-byte account reference names no validator: charged.
            auto const byAccount = squelch(makeSlice(accountReference));
            BEAST_EXPECTS(byAccount == resource::kFeeInvalidData, byAccount.label());

            // No validator key: charged.
            auto const peer = createPeer(env);
            peer->onMessage(std::make_shared<protocol::TMSquelch>());
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeInvalidData, peer->feeCharge().label());
        }
    }

    void
    testUovListApplied()
    {
        testcase("A UOV publisher list is applied without QuantumUOV");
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

        auto const manifest = base64Encode(jtx::uovMasterManifest(master, signing, 1));
        auto const signature = strHex(jtx::uovSign(signing, makeSlice(base64Decode(blob))));
        auto const send = [&](CapturePeer& peer, std::string const& sentBlob) {
            auto const m = std::make_shared<protocol::TMValidatorListCollection>();
            m->set_manifest(manifest);
            m->set_version(2);
            auto& entry = *m->add_blobs();
            entry.set_blob(sentBlob);
            entry.set_signature(signature);
            peer.onMessage(m);
        };

        auto const peer = createPeer(env);
        send(*peer, blob);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        BEAST_EXPECT(env.app().getValidators().listed(validator));

        // The same list, with a character after the blob that base64 does not read, is a
        // list of the same sequence: the peer is charged as for useless data.
        send(*peer, blob + "!");
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeUselessData, peer->feeCharge().label());
        BEAST_EXPECT(env.app().getValidators().listed(validator));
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
    // ledger sequence, as a later validated ledger with the same entries would. With `gate`, each
    // read waits until the gate is ready. With `substitute`, a read at the key of that entry
    // returns it, whatever the type the reader asks for.
    class ReadRecordingView final : public ReadView
    {
    public:
        explicit ReadRecordingView(
            ReadView const& base,
            std::optional<LedgerIndex> seq = std::nullopt,
            std::shared_future<void> gate = {},
            SLE::const_pointer substitute = nullptr)
            : base_(base)
            , header_(base.header())
            , gate_(std::move(gate))
            , substitute_(std::move(substitute))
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
            if (substitute_ && substitute_->key() == k.key)
                return substitute_;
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
        SLE::const_pointer substitute_;
        mutable std::unordered_set<uint256, beast::Uhash<>> reads_;
        mutable std::size_t readCalls_ = 0;
    };

    // A server on a network whose id requires sfNetworkID, as an unsigned SetManifest does.
    static std::unique_ptr<Config>
    manifestConfig()
    {
        return jtx::envconfig([](std::unique_ptr<Config> cfg) {
            cfg->networkId = 21337;
            // The amount fundMasterAccount gives pays for three uov manifests at this fee only.
            cfg->fees.referenceFee = 10;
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
            false,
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
            {
                auto const result = publish(env, jtx::uovMasterManifest(master, signing, 1));
                BEAST_EXPECTS(result == "tesSUCCESS", result);
            }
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
        {
            auto const result = publish(env, jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }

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
        {
            auto const result =
                publish(env, jtx::uovMasterManifest(trustedMaster, trustedSigning, 1));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        {
            auto const result =
                publish(env, jtx::uovValidatorManifest(untrustedMaster, untrustedSigning, 1));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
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
            auto const reference = [](std::size_t i) { return unknownReference(i); };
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

        {
            auto const result = publish(env, jtx::uovMasterManifest(master, first, 1));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        BEAST_EXPECT(keyForm(first));

        {
            auto const result = publish(env, jtx::uovMasterManifest(master, second, 2));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
        env.close();
        BEAST_EXPECT(keyForm(second));
        BEAST_EXPECT(!keyForm(first));

        // The lookup reads the ledger only on a miss. A revocation reaches the server's cache when
        // the next round applies the trusted manifests of the ledger it builds on; trust in the
        // master key then ends, and no key form is found for its signing reference.
        {
            auto const result = publish(env, jtx::uovMasterRevocation(master));
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }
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

    void
    testLookupNotAReference()
    {
        testcase("ManifestLookup looks up no key that is not a validator reference");
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto& jobQueue = env.app().getJobQueue();

        ManifestCache cache;
        ManifestLookup lookup{env.journal};
        auto const view = std::make_shared<ReadRecordingView const>(*validated);
        BEAST_EXPECT(!lookup.keyFromLedger(
            randomKeyPair(KeyType::Secp256k1).first,
            view,
            cache,
            env.app().getValidators(),
            jobQueue));
        jobQueue.rendezvous();
        BEAST_EXPECTS(view->readCount() == 0, std::to_string(view->readCount()));
        BEAST_EXPECTS(lookup.missCount() == 0, std::to_string(lookup.missCount()));
    }

    void
    testLookupNoValidatedLedger()
    {
        testcase("ManifestLookup without a validated ledger finds no key and records no miss");
        jtx::Env env{*this, uovFeatures(true)};
        auto& jobQueue = env.app().getJobQueue();

        ManifestCache cache;
        ManifestLookup lookup{env.journal};
        BEAST_EXPECT(!lookup.keyFromLedger(
            unknownReference(0), nullptr, cache, env.app().getValidators(), jobQueue));
        jobQueue.rendezvous();
        BEAST_EXPECTS(lookup.missCount() == 0, std::to_string(lookup.missCount()));
    }

    void
    testLookupOneJobPerLedger()
    {
        testcase("ManifestLookup adds one job for a validated ledger");
        auto const& master = fixedKey(1);
        auto const& signing = fixedKey(0);
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.reference);
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto const& validators = env.app().getValidators();
        auto& jobQueue = env.app().getJobQueue();

        // The validated ledger with the manifest of the trusted master, as SetManifest stores it.
        OpenView stored{&*validated};
        stored.rawInsert(manifestEntry(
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
        ManifestLookup lookup{beast::Journal{sink}};
        BEAST_EXPECT(!lookup.keyFromLedger(signing.reference, view, cache, validators, jobQueue));
        BEAST_EXPECT(!lookup.keyFromLedger(signing.reference, view, cache, validators, jobQueue));
        release.set_value();
        jobQueue.rendezvous();
        BEAST_EXPECTS(view->readCalls() == 1, std::to_string(view->readCalls()));

        auto const form =
            lookup.keyFromLedger(signing.reference, view, cache, validators, jobQueue);
        BEAST_EXPECT(form && *form == signing.keyForm);
        BEAST_EXPECTS(view->readCalls() == 1, std::to_string(view->readCalls()));
    }

    void
    testLookupQueueStopped()
    {
        testcase("ManifestLookup with a stopped job queue reads nothing and records no miss");
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto const& validators = env.app().getValidators();
        auto& jobQueue = env.app().getJobQueue();
        jobQueue.stop();

        ManifestCache cache;
        ManifestLookup lookup{env.journal};
        auto const view = std::make_shared<ReadRecordingView const>(*validated);
        auto const reference = unknownReference(0);
        // The queue takes no job, so each look tries to add one again.
        BEAST_EXPECT(!lookup.keyFromLedger(reference, view, cache, validators, jobQueue));
        BEAST_EXPECT(!lookup.keyFromLedger(reference, view, cache, validators, jobQueue));
        BEAST_EXPECTS(view->readCount() == 0, std::to_string(view->readCount()));
        BEAST_EXPECTS(lookup.missCount() == 0, std::to_string(lookup.missCount()));
    }

    void
    testLookupCopyOfAnotherType()
    {
        testcase("ManifestLookup skips an entry of another type at the manifest key");
        jtx::Account const master{"lookupMaster", KeyType::Ed25519};
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.pk());
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;

        // A ticket at the key where the manifest of the trusted master is stored.
        auto const key = keylet::manifest(master.pk());
        auto const view = std::make_shared<ReadRecordingView const>(
            *validated,
            std::nullopt,
            std::shared_future<void>{},
            std::make_shared<SLE const>(Keylet{ltTICKET, key.key}));

        ManifestCache cache;
        ManifestLookup lookup{env.journal};
        BEAST_EXPECT(!lookUp(env, lookup, unknownReference(0), view, cache));
        BEAST_EXPECT(view->wasRead(key));
        BEAST_EXPECT(!cache.getSequence(master.pk()));
        BEAST_EXPECTS(lookup.missCount() == 1, std::to_string(lookup.missCount()));
    }

    void
    testLookupRevokedMaster()
    {
        testcase("ManifestLookup applies no ledger copy of a revoked master key");
        auto const& master = fixedKey(1);
        auto const& signing = fixedKey(0);
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.reference);
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;

        // The cache holds the revocation; the ledger holds an earlier manifest.
        ManifestCache cache;
        auto revocation = deserializeManifest(jtx::uovMasterRevocation(master));
        if (!BEAST_EXPECT(revocation))
            return;
        BEAST_EXPECT(
            cache.applyManifest(std::move(*revocation), ManifestRateLimitCapPolicy::Uncapped) ==
            ManifestDisposition::Accepted);

        OpenView stored{&*validated};
        stored.rawInsert(manifestEntry(
            keylet::manifest(master.reference),
            calcAccountID(master.reference),
            jtx::uovMasterManifest(master, signing, 1)));
        auto const view = std::make_shared<ReadRecordingView const>(stored);

        StreamSink sink{beast::Severity::Trace};
        ManifestLookup lookup{beast::Journal{sink}};
        BEAST_EXPECT(!lookUp(env, lookup, signing.reference, view, cache));
        BEAST_EXPECT(view->wasRead(keylet::manifest(master.reference)));
        BEAST_EXPECT(cache.revoked(master.reference));
        BEAST_EXPECT(!cache.getSigningKeyForm(signing.reference));
    }

    void
    testLookupRefusedSameSequence()
    {
        testcase("ManifestLookup does not check again a copy with a refused sequence");
        auto const& master = fixedKey(1);
        auto const& signing = fixedKey(0);
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.reference);
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;
        auto const key = keylet::manifest(master.reference);
        auto const manifest = jtx::uovMasterManifest(master, signing, 2);

        StreamSink sink{beast::Severity::Trace};
        ManifestCache cache;
        ManifestLookup lookup{beast::Journal{sink}};

        // A copy with sequence 2 whose master signature does not verify: refused.
        auto forgedEntry = manifestEntry(key, calcAccountID(master.reference), manifest);
        auto signature = forgedEntry->getFieldVL(sfMasterSignature);
        signature[signature.size() / 2] ^= 0xff;
        forgedEntry->setFieldVL(sfMasterSignature, signature);
        OpenView forged{&*validated};
        forged.rawInsert(forgedEntry);
        BEAST_EXPECT(!lookUp(
            env,
            lookup,
            signing.reference,
            std::make_shared<ReadRecordingView const>(forged),
            cache));
        BEAST_EXPECT(!cache.getSequence(master.reference));

        // The next validated ledger holds a copy with the same sequence that verifies. It is
        // read, and it is not applied.
        OpenView valid{&*validated};
        valid.rawInsert(manifestEntry(key, calcAccountID(master.reference), manifest));
        auto const next =
            std::make_shared<ReadRecordingView const>(valid, validated->header().seq + 1);
        BEAST_EXPECT(!lookUp(env, lookup, signing.reference, next, cache));
        BEAST_EXPECT(next->wasRead(key));
        BEAST_EXPECT(!cache.getSequence(master.reference));
    }

    void
    testLookupCopyDoesNotParse()
    {
        testcase("ManifestLookup refuses a copy that does not parse");
        jtx::Account const master{"lookupMaster", KeyType::Ed25519};
        jtx::Account const signing{"lookupSigning", KeyType::Ed25519};
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.pk());
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;

        // A copy whose sfPublicKey is 33 bytes that are a key of no type.
        auto const key = keylet::manifest(master.pk());
        auto entry = manifestEntry(key, master.id(), jtx::makeManifest(master, signing, 1));
        Blob notAKey(33, 0x00);
        notAKey[0] = 0x05;
        entry->setFieldVL(sfPublicKey, notAKey);
        OpenView stored{&*validated};
        stored.rawInsert(entry);
        auto const view = std::make_shared<ReadRecordingView const>(stored);

        StreamSink sink{beast::Severity::Trace};
        ManifestCache cache;
        ManifestLookup lookup{beast::Journal{sink}};
        BEAST_EXPECT(!lookUp(env, lookup, unknownReference(0), view, cache));
        BEAST_EXPECT(view->wasRead(key));
        BEAST_EXPECT(!cache.getSequence(master.pk()));
    }

    void
    testLookupCopyKeyNotEnabled()
    {
        testcase("ManifestLookup refuses a copy with a key the rules do not accept");
        auto const& master = fixedKey(1);
        auto const signing = randomKeyPair(KeyType::Secp256k1);
        jtx::Env env{*this, uovFeatures(true)};
        env.close();
        trust(env, master.reference);
        auto const validated = env.app().getLedgerMaster().getValidatedLedger();
        if (!BEAST_EXPECT(validated))
            return;

        // A uov master key over a secp256k1 signing key.
        auto const key = keylet::manifest(master.reference);
        OpenView stored{&*validated};
        stored.rawInsert(manifestEntry(
            key, calcAccountID(master.reference), jtx::uovMasterManifest(master, signing, 2)));
        auto const view = std::make_shared<ReadRecordingView const>(stored);

        StreamSink sink{beast::Severity::Trace};
        ManifestCache cache;
        ManifestLookup lookup{beast::Journal{sink}};
        BEAST_EXPECT(!lookUp(env, lookup, unknownReference(0), view, cache));
        BEAST_EXPECT(view->wasRead(key));
        BEAST_EXPECT(!cache.getSequence(master.reference));
    }

    void
    testManifestStream()
    {
        testcase("The manifests stream sends each accepted manifest to its live subscribers");
        using namespace std::chrono_literals;
        auto const& master = fixedKey(1);
        auto const& signing = fixedKey(0);
        std::string const masterText{
            "F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4"};
        std::string const signingText{
            "F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7"};

        jtx::Env env{*this, uovFeatures(true)};
        auto const peer = createPeer(env);
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const send = [&](std::string const& manifest) {
            auto const m = std::make_shared<protocol::TMManifests>();
            m->add_list()->set_stobject(manifest);
            overlay.onManifests(m, peer);
        };

        auto const wsc = makeWSClient(env.app().config());
        {
            json::Value stream;
            stream[jss::streams] = json::ValueType::Array;
            stream[jss::streams].append("manifests");
            auto const jv = wsc->invoke("subscribe", stream);
            BEAST_EXPECTS(jv[jss::status] == "success", to_string(jv));
        }
        // The stream message of the manifest with sequence `seq`.
        auto const received = [&wsc](std::uint32_t seq) {
            return wsc->findMsg(5s, [seq](json::Value const& jv) {
                return jv[jss::type] == "manifestReceived" && jv[jss::seq].asUInt() == seq;
            });
        };

        // A manifest of a uov master key over a uov signing key, with a domain.
        {
            std::string const domain{"example.com"};
            STObject st(sfGeneric);
            st[sfSequence] = 1;
            st[sfPublicKey] = makeSlice(master.keyForm);
            st[sfDomain] = makeSlice(domain);
            st[sfSigningPubKey] = makeSlice(signing.keyForm);
            Serializer data;
            data.add32(HashPrefix::Manifest);
            st.addWithoutSigningFields(data);
            st[sfSignature] = makeSlice(jtx::uovSign(signing, data.slice()));
            st[sfMasterSignature] = makeSlice(jtx::uovSign(master, data.slice()));
            Serializer s;
            st.add(s);
            send(std::string(static_cast<char const*>(s.data()), s.size()));

            auto const jv = received(1);
            BEAST_EXPECT(jv);
            if (!jv)
                return;
            BEAST_EXPECTS((*jv)[jss::master_key] == masterText, to_string(*jv));
            BEAST_EXPECTS((*jv)[jss::signing_key] == signingText, to_string(*jv));
            BEAST_EXPECTS((*jv)[jss::domain] == "example.com", to_string(*jv));
        }

        // A revocation names no signing key and carries no signature of one.
        {
            send(jtx::uovMasterRevocation(master));
            auto const jv = received(std::numeric_limits<std::uint32_t>::max());
            BEAST_EXPECT(jv);
            if (!jv)
                return;
            BEAST_EXPECTS((*jv)[jss::master_key] == masterText, to_string(*jv));
            BEAST_EXPECT(!jv->isMember(jss::signing_key));
            BEAST_EXPECT(!jv->isMember(jss::signature));
        }

        // A subscriber whose last reference is gone while the stream still holds its entry:
        // the next manifest erases the entry, and the live client still gets the manifest.
        {
            struct SilentSubscriber final : InfoSub
            {
                using InfoSub::InfoSub;

                void
                send(json::Value const&, bool) override
                {
                }
            };

            jtx::Account const classical{"streamMaster", KeyType::Ed25519};
            jtx::Account const classicalSigning{"streamSigning", KeyType::Ed25519};
            auto& ops = env.app().getOPs();
            std::optional<bool> heldAfterSend;
            {
                auto owned = std::make_unique<SilentSubscriber>(ops);
                auto const seq = owned->getSeq();
                // The deleter runs when the last reference is gone, before the subscriber
                // removes its own entries.
                std::shared_ptr<InfoSub> const subscriber{
                    owned.release(), [&](InfoSub* expired) {
                        std::unique_ptr<InfoSub> const owner{expired};
                        send(jtx::makeManifest(classical, classicalSigning, 1));
                        heldAfterSend = ops.unsubManifests(seq);
                    }};
                BEAST_EXPECT(ops.subManifests(subscriber));
            }
            BEAST_EXPECT(heldAfterSend == false);

            auto const classicalText = toBase58(TokenType::NodePublic, classical.pk());
            BEAST_EXPECT(wsc->findMsg(5s, [&classicalText](json::Value const& jv) {
                return jv[jss::type] == "manifestReceived" && jv[jss::master_key] == classicalText;
            }));
        }
    }

    void
    testManifestsUntrustedCap()
    {
        testcase("TMManifests applies at most the configured count of untrusted manifests");
        jtx::Account const trusted{"trusted", KeyType::Ed25519};
        jtx::Account const trustedSigning{"trustedSigning", KeyType::Ed25519};
        // The log is captured at trace severity so that each line of the handler is written.
        // Its text is not checked.
        std::string logs;
        jtx::Env env{
            *this,
            cappedConfig(trusted.pk()),
            uovFeatures(true),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        auto const peer = createPeer(env);
        auto const other = createPeer(env);
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const& manifests = env.app().getValidatorManifests();

        // A manifest with no uov key whose signature does not verify: not applied, not
        // charged, not relayed.
        {
            jtx::Account const master{"forgedMaster", KeyType::Ed25519};
            jtx::Account const signing{"forgedSigning", KeyType::Ed25519};
            auto const manifest = jtx::makeManifest(master, signing, 1);
            STObject st(sfGeneric);
            SerialIter sit(manifest.data(), manifest.size());
            st.set(sit);
            auto sig = st.getFieldVL(sfSignature);
            sig[0] ^= 0xFF;
            st.setFieldVL(sfSignature, sig);
            Serializer s;
            st.add(s);

            auto const m = std::make_shared<protocol::TMManifests>();
            m->add_list()->set_stobject(std::string(s.slice().begin(), s.slice().end()));
            overlay.onManifests(m, peer);
            BEAST_EXPECT(!manifests.getSequence(master.pk()));
            BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
            BEAST_EXPECTS(other->sent().empty(), std::to_string(other->sent().size()));
        }

        // One message: 51 untrusted manifests, then the manifest of the listed validator.
        std::vector<jtx::Account> masters;
        auto const m = std::make_shared<protocol::TMManifests>();
        for (int i = 0; i < 51; ++i)
        {
            masters.emplace_back("capMaster" + std::to_string(i), KeyType::Ed25519);
            jtx::Account const signing{"capSigning" + std::to_string(i), KeyType::Ed25519};
            m->add_list()->set_stobject(jtx::makeManifest(masters.back(), signing, 1));
        }
        auto const trustedManifest = jtx::makeManifest(trusted, trustedSigning, 1);
        m->add_list()->set_stobject(trustedManifest);
        overlay.onManifests(m, peer);

        // The first 50 untrusted manifests and the listed one are applied; the sender is
        // charged once for the untrusted manifest past the count.
        BEAST_EXPECTS(
            peer->charges() == std::vector<resource::Charge>{resource::kFeeMalformedRequest},
            std::to_string(peer->charges().size()));
        auto const applied = std::ranges::count_if(
            masters.begin(), masters.begin() + 50, [&manifests](jtx::Account const& master) {
                return manifests.getSequence(master.pk()) == 1u;
            });
        BEAST_EXPECTS(applied == 50, std::to_string(applied));
        BEAST_EXPECT(!manifests.getSequence(masters[50].pk()));
        BEAST_EXPECT(manifests.getSequence(trusted.pk()) == 1u);

        // The other peer gets the applied manifests in one message.
        if (!BEAST_EXPECTS(other->sent().size() == 1, std::to_string(other->sent().size())))
            return;
        auto const relayed = manifestsOf(other->sent().front());
        BEAST_EXPECT(relayed);
        if (!relayed)
            return;
        BEAST_EXPECTS(relayed->list_size() == 51, std::to_string(relayed->list_size()));
        BEAST_EXPECT(holds(*relayed, trustedManifest));
        BEAST_EXPECT(!holds(*relayed, m->list(50).stobject()));
    }

    void
    testGetManifestsMessages()
    {
        testcase("The manifests sent to a peer hold each listed one and a bounded count of others");
        jtx::Account const trusted{"trusted", KeyType::Ed25519};
        jtx::Account const trustedSigning{"trustedSigning", KeyType::Ed25519};
        jtx::Account const trustedNext{"trustedNext", KeyType::Ed25519};
        jtx::Env env{*this, cappedConfig(trusted.pk()), uovFeatures(true)};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
        auto const apply = [&](std::string const& manifest) {
            auto m = deserializeManifest(manifest);
            if (!m)
                return ManifestDisposition::Invalid;
            return env.app().getValidatorManifests().applyManifest(
                std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        };

        // An empty cache: no message.
        BEAST_EXPECT(overlay.getManifestsMessages().empty());

        // The listed validator's manifest and 51 others: one message with the listed one and
        // 50 of the others, each made known to the HashRouter.
        auto const trustedManifest = jtx::makeManifest(trusted, trustedSigning, 1);
        BEAST_EXPECT(apply(trustedManifest) == ManifestDisposition::Accepted);
        for (int i = 0; i < 51; ++i)
        {
            jtx::Account const master{"capMaster" + std::to_string(i), KeyType::Ed25519};
            jtx::Account const signing{"capSigning" + std::to_string(i), KeyType::Ed25519};
            BEAST_EXPECT(
                apply(jtx::makeManifest(master, signing, 1)) == ManifestDisposition::Accepted);
        }
        auto const first = overlay.getManifestsMessages();
        if (!BEAST_EXPECTS(first.size() == 1, std::to_string(first.size())))
            return;
        {
            auto const sent = manifestsOf(first.front());
            BEAST_EXPECT(sent);
            if (!sent)
                return;
            BEAST_EXPECTS(sent->list_size() == 51, std::to_string(sent->list_size()));
            BEAST_EXPECT(holds(*sent, trustedManifest));
            auto const parsed = deserializeManifest(trustedManifest);
            BEAST_EXPECT(parsed);
            if (!parsed)
                return;
            BEAST_EXPECT(suppressed(env, parsed->hash()));
        }

        // No manifest changed: the same message object.
        auto const second = overlay.getManifestsMessages();
        BEAST_EXPECT(second.size() == 1 && second.front() == first.front());

        // A new manifest of the listed validator: a new message that holds it.
        auto const nextManifest = jtx::makeManifest(trusted, trustedNext, 2);
        BEAST_EXPECT(apply(nextManifest) == ManifestDisposition::Accepted);
        auto const third = overlay.getManifestsMessages();
        if (!BEAST_EXPECTS(third.size() == 1, std::to_string(third.size())))
            return;
        BEAST_EXPECT(third.front() != first.front());
        auto const sent = manifestsOf(third.front());
        BEAST_EXPECT(sent);
        if (!sent)
            return;
        BEAST_EXPECTS(sent->list_size() == 51, std::to_string(sent->list_size()));
        BEAST_EXPECT(holds(*sent, nextManifest));
        BEAST_EXPECT(!holds(*sent, trustedManifest));
    }

    void
    testGetManifestsMessagesUov()
    {
        testcase("The manifests sent to a peer hold one with a uov key only with QuantumUOV");
        jtx::Account const classicalMaster{"classicalMaster", KeyType::Ed25519};
        jtx::Account const classicalSigning{"classicalSigning", KeyType::Ed25519};
        jtx::Env env{*this, uovFeatures(false)};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());

        auto const classical = jtx::makeManifest(classicalMaster, classicalSigning, 1);
        auto const uovManifest =
            jtx::uovValidatorManifest(randomKeyPair(KeyType::Secp256k1), fixedKey(0), 1);
        for (auto const& manifest : {classical, uovManifest})
        {
            auto parsed = deserializeManifest(manifest);
            if (!BEAST_EXPECT(parsed))
                return;
            BEAST_EXPECT(
                env.app().getValidatorManifests().applyManifest(
                    std::move(*parsed), ManifestRateLimitCapPolicy::Uncapped) ==
                ManifestDisposition::Accepted);
        }

        // QuantumUOV is not in the validated ledger: only the manifest with no uov key.
        {
            auto const messages = overlay.getManifestsMessages();
            if (!BEAST_EXPECTS(messages.size() == 1, std::to_string(messages.size())))
                return;
            auto const sent = manifestsOf(messages.front());
            if (!BEAST_EXPECT(sent))
                return;
            BEAST_EXPECTS(sent->list_size() == 1, std::to_string(sent->list_size()));
            BEAST_EXPECT(holds(*sent, classical));
        }

        // QuantumUOV is in the validated ledger, and no manifest changed: both manifests.
        env.enableFeature(featureQuantumUOV);
        env.close();
        {
            auto const messages = overlay.getManifestsMessages();
            if (!BEAST_EXPECTS(messages.size() == 1, std::to_string(messages.size())))
                return;
            auto const sent = manifestsOf(messages.front());
            if (!BEAST_EXPECT(sent))
                return;
            BEAST_EXPECTS(sent->list_size() == 2, std::to_string(sent->list_size()));
            BEAST_EXPECT(holds(*sent, classical));
            BEAST_EXPECT(holds(*sent, uovManifest));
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
        testSquelchKeyForms();
        testManifestsSplit();
        testUovListApplied();
        testUovManifestCost();
        testClusterUovProposal();
        testUovMasterKeyCached();
        testManifestGossipOff();
        testLedgerKeyForm();
        testLedgerKeyFormBeforePublication();
        testManifestLookup();
        testManifestLookupRotation();
        testManifestLookupGate();
        testLookupNotAReference();
        testLookupNoValidatedLedger();
        testLookupOneJobPerLedger();
        testLookupQueueStopped();
        testLookupCopyOfAnotherType();
        testLookupRevokedMaster();
        testLookupRefusedSameSequence();
        testLookupCopyDoesNotParse();
        testLookupCopyKeyNotEnabled();
        testManifestStream();
        testManifestsUntrustedCap();
        testGetManifestsMessages();
        testGetManifestsMessagesUov();
    }
};

BEAST_DEFINE_TESTSUITE(UOVPeerGate, overlay, xrpl);

}  // namespace xrpl::test
