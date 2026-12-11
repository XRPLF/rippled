#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/overlay/CapturePeer.h>
#include <test/overlay/ValidatorTrust.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Slot.h>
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
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/UOVKey.h>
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
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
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

    // Deliver `manifest` as the one entry of a TMManifests of `peer`.
    // Gives a TMManifests message to the overlay as PeerImp does. The overlay queues the
    // message and a job applies it; the function returns when no job runs.
    static void
    applyManifests(
        jtx::Env& env,
        std::shared_ptr<protocol::TMManifests> const& m,
        std::shared_ptr<CapturePeer> const& peer)
    {
        dynamic_cast<OverlayImpl&>(env.app().getOverlay())
            .enqueueManifests(m, peer, m->SpaceUsedLong());
        env.app().getJobQueue().rendezvous();
    }

    static void
    sendManifest(
        jtx::Env& env,
        std::shared_ptr<CapturePeer> const& peer,
        std::string const& manifest)
    {
        auto const m = std::make_shared<protocol::TMManifests>();
        m->add_list()->set_stobject(manifest);
        applyManifests(env, m, peer);
    }

    // The count of key expansions of the process, read when no job of `env` runs, so that no
    // job expands a key between two reads.
    static std::uint64_t
    expansionCount(jtx::Env& env)
    {
        env.app().getJobQueue().rendezvous();
        return uov::detail::expansionCount();
    }

    // The TMValidation that carries the serialized validation `s`.
    static std::shared_ptr<protocol::TMValidation>
    validationMessage(Serializer const& s)
    {
        auto m = std::make_shared<protocol::TMValidation>();
        m->set_validation(s.data(), s.size());
        return m;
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

    // A server whose two manifest counts are 50 each, so that a TMManifests holds at most 100
    // entries, and that lists each of `listed` in [validators].
    static std::unique_ptr<Config>
    entryBoundConfig(std::vector<jtx::Account> const& listed)
    {
        return jtx::envconfig([&listed](std::unique_ptr<Config> cfg) {
            cfg->maxTrustedCount = 50;
            cfg->maxUntrustedCount = 50;
            for (auto const& master : listed)
            {
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, master.pk()));
            }
            return cfg;
        });
    }

    // `listed` master keys with one manifest each, and the manifests of 50 other master keys.
    struct EntryBoundManifests
    {
        std::vector<jtx::Account> masters;
        std::vector<std::string> listed;
        std::vector<std::string> unlisted;
    };

    static EntryBoundManifests
    entryBoundManifests(int listed)
    {
        EntryBoundManifests result;
        for (int i = 0; i < listed; ++i)
        {
            result.masters.emplace_back("listedMaster" + std::to_string(i), KeyType::Ed25519);
            jtx::Account const signing{"listedSigning" + std::to_string(i), KeyType::Ed25519};
            result.listed.push_back(jtx::makeManifest(result.masters.back(), signing, 1));
        }
        for (int i = 0; i < 50; ++i)
        {
            jtx::Account const master{"unlistedMaster" + std::to_string(i), KeyType::Ed25519};
            jtx::Account const signing{"unlistedSigning" + std::to_string(i), KeyType::Ed25519};
            result.unlisted.push_back(jtx::makeManifest(master, signing, 1));
        }
        return result;
    }

    // The TMManifests of each of `messages`, after a check that none holds more than 100 entries.
    std::vector<protocol::TMManifests>
    boundedManifestsOf(std::vector<std::shared_ptr<Message>> const& messages)
    {
        std::vector<protocol::TMManifests> result;
        for (auto const& message : messages)
        {
            auto const manifests = manifestsOf(message);
            if (!BEAST_EXPECT(manifests))
                continue;
            BEAST_EXPECTS(manifests->list_size() <= 100, std::to_string(manifests->list_size()));
            result.push_back(*manifests);
        }
        return result;
    }

    // The count of `manifests` that one of `messages` holds.
    static std::ptrdiff_t
    heldCount(
        std::vector<protocol::TMManifests> const& messages,
        std::vector<std::string> const& manifests)
    {
        return std::ranges::count_if(manifests, [&messages](std::string const& manifest) {
            return std::ranges::any_of(
                messages, [&manifest](auto const& m) { return holds(m, manifest); });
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

    // A full validation signed by the uov key `signing`, serialized. It names the ledger of
    // sequence `ledger`, whose hash is the same number.
    static Serializer
    uovValidation(
        jtx::Env& env,
        jtx::UOVValidatorKey const& signing,
        NodeID const& nodeID,
        std::uint32_t ledger = 3)
    {
        auto const val = std::make_shared<STValidation>(
            env.app().getTimeKeeper().closeTime(),
            signing.reference,
            signing.seed,
            nodeID,
            [ledger](STValidation& v) {
                v.setFieldU32(sfLedgerSequence, ledger);
                v.setFieldH256(sfLedgerHash, UInt256{ledger});
                v.setFlag(kVfFullValidation);
            });
        Serializer s;
        val->add(s);
        return s;
    }

    // `manifest` with the first byte of its `field` changed.
    static std::string
    withChangedByte(std::string const& manifest, SF_VL const& field)
    {
        STObject st(sfGeneric);
        SerialIter sit(manifest.data(), manifest.size());
        st.set(sit);
        auto value = st.getFieldVL(field);
        value[0] ^= 0xFF;
        st.setFieldVL(field, value);
        Serializer s;
        st.add(s);
        return std::string(s.slice().begin(), s.slice().end());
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
        auto const reference = jtx::uovKey(0).reference;
        auto const accountReference = uov::makeAccountReference(calcAccountID(reference));
        std::string const s64(64, 'x'), s72(72, 'x'), s73(73, 'x'), s134(134, 'x'), s135(135, 'x'),
            s136(136, 'x');
        auto const valid = [](Slice const& key, std::string const& sig) {
            return xrpl::detail::proposalKeyAndSignatureValid(key, makeSlice(sig));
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
    testUOVManifests(FeatureBitset features)
    {
        for (bool const uov : {false, true})
        {
            testcase << "Manifests with a uov signing key" << (uov ? " with" : " without")
                     << " QuantumUOV";
            // The two master keys are in [validators]: the server holds the manifest of a
            // master key that no list has in probation, and relays it to no peer.
            std::vector<std::pair<PublicKey, SecretKey>> const masters{
                randomKeyPair(KeyType::Secp256k1), randomKeyPair(KeyType::Ed25519)};
            // The Env adds its amendments after its first ledger is validated, so one more
            // is closed.
            jtx::Env env{
                *this,
                jtx::envconfig([&masters](std::unique_ptr<Config> cfg) {
                    for (auto const& master : masters)
                    {
                        cfg->section(Sections::kValidators)
                            .append(toBase58(TokenType::NodePublic, master.first));
                    }
                    return cfg;
                }),
                uov ? features : features - featureQuantumUOV};
            env.close();
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& manifests = env.app().getValidatorManifests();

            // A secp256k1 or Ed25519 master over a uov signing key: applied in both states,
            // and relayed only with featureQuantumUOV.
            std::size_t keyIndex = 0;
            for (auto const& master : masters)
            {
                auto const& signing = jtx::uovKey(keyIndex++);
                auto const manifest = jtx::uovValidatorManifest(master, signing, 1);
                sendManifest(env, peer, manifest);
                BEAST_EXPECT(manifests.getSequence(master.first) == 1);
                BEAST_EXPECT(manifests.getSigningKey(master.first) == signing.reference);
                BEAST_EXPECT(sentManifest(*other, manifest) == uov);
            }

            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        }
    }

    void
    testUOVMasterManifest(FeatureBitset features)
    {
        for (bool const uov : {false, true})
        {
            testcase << "Manifest with a uov master key" << (uov ? " with" : " without")
                     << " QuantumUOV";
            jtx::Env env{*this, uov ? features : features - featureQuantumUOV};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& manifests = env.app().getValidatorManifests();

            // A uov master over a uov signing key, about 93.5 KB: applied in both states,
            // and the validator is known by its reference.
            auto const& master = jtx::uovKey(0);
            auto const& signing = jtx::uovKey(1);
            auto const manifest = jtx::uovMasterManifest(master, signing, 1);
            BEAST_EXPECTS(manifest.size() == 93'474, std::to_string(manifest.size()));
            sendManifest(env, peer, manifest);
            BEAST_EXPECT(manifests.getSigningKey(master.reference) == signing.reference);

            {
                auto const s = uovValidation(env, signing, calcNodeID(master.reference));
                auto const m = validationMessage(s);
                peer->onMessage(m);
                BEAST_EXPECT(relayedFor(env, *other, signing.reference));
                BEAST_EXPECT(suppressed(env, validationUniqueId(s.slice())));
            }

            // A uov master over a secp256k1 signing key: refused.
            auto const& classicalUnder = jtx::uovKey(2);
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            sendManifest(env, peer, jtx::uovMasterManifest(classicalUnder, secp, 1));
            BEAST_EXPECT(!manifests.getSequence(classicalUnder.reference));

            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }
    }

    void
    testUOVValidation(FeatureBitset features)
    {
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const nodeID = calcNodeID(master.first);

        // A current manifest: the validation reaches the HashRouter and is relayed, with and
        // without featureQuantumUOV.
        for (bool const uov : {false, true})
        {
            testcase << "Validation by a uov validator reference" << (uov ? " with" : " without")
                     << " QuantumUOV";
            jtx::Env env{*this, uov ? features : features - featureQuantumUOV};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& signing = jtx::uovKey(0);
            applyUOVManifest(env, master, signing, 1);

            auto const s = uovValidation(env, signing, nodeID);
            auto const m = validationMessage(s);
            peer->onMessage(m);
            BEAST_EXPECT(relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(suppressed(env, validationUniqueId(s.slice())));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }

        // No manifest, a rotated key, or a revoked master key: dropped, not charged, not relayed.
        // The server holds the key of a validation before it reads the validation, so a copy of
        // a dropped validation is a duplicate.
        enum class Held { NoManifest, Rotated, Revoked };
        for (auto const& [held, label] : {
                 std::pair{Held::NoManifest, "no manifest"},
                 std::pair{Held::Rotated, "a rotated key"},
                 std::pair{Held::Revoked, "a revoked master key"},
             })
        {
            testcase << "Validation by a uov validator reference of " << label;
            jtx::Env env{*this, features};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& signing = jtx::uovKey(1);
            auto validator = nodeID;
            switch (held)
            {
                case Held::NoManifest:
                    break;
                case Held::Rotated:
                    applyUOVManifest(env, master, signing, 1);
                    applyUOVManifest(env, master, jtx::uovKey(2), 2);
                    break;
                case Held::Revoked: {
                    // A uov master key, which jtx has a revocation for.
                    auto const& uovMaster = jtx::uovKey(0);
                    validator = calcNodeID(uovMaster.reference);
                    for (auto const& manifest : {
                             jtx::uovMasterManifest(uovMaster, signing, 1),
                             jtx::uovMasterRevocation(uovMaster),
                         })
                    {
                        auto m = deserializeManifest(manifest);
                        if (!BEAST_EXPECT(m))
                            continue;
                        auto const disposition = env.app().getValidatorManifests().applyManifest(
                            std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
                        BEAST_EXPECTS(
                            disposition == ManifestDisposition::Accepted, to_string(disposition));
                    }
                    BEAST_EXPECT(env.app().getValidatorManifests().revoked(uovMaster.reference));
                    break;
                }
            }

            auto const s = uovValidation(env, signing, validator);
            auto const m = validationMessage(s);
            peer->onMessage(m);
            BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(suppressed(env, validationUniqueId(s.slice())));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }
    }

    void
    testUOVProposal(FeatureBitset features)
    {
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
            testcase << "Proposal by a uov validator reference" << (uov ? " with" : " without")
                     << " QuantumUOV";
            jtx::Env env{*this, relayUntrusted(), uov ? features : features - featureQuantumUOV};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& signing = jtx::uovKey(0);
            applyUOVManifest(env, master, signing, 1);

            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            BEAST_EXPECT(relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(suppressed(env, key));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }

        // No manifest, or a rotated key: dropped, not charged, not relayed.
        for (bool const rotated : {false, true})
        {
            testcase << "Proposal by a uov validator reference of "
                     << (rotated ? "a rotated key" : "no manifest");
            jtx::Env env{*this, relayUntrusted(), features};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& signing = jtx::uovKey(1);
            if (rotated)
            {
                applyUOVManifest(env, master, signing, 1);
                applyUOVManifest(env, master, jtx::uovKey(2), 2);
            }

            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
            BEAST_EXPECT(!suppressed(env, key));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }
    }

    void
    testUOVSquelch(FeatureBitset features)
    {
        testcase("Squelch by a uov validator reference");
        auto const& signing = jtx::uovKey(0);
        auto const accountReference = uov::makeAccountReference(calcAccountID(signing.reference));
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
            testcase << "Squelch by a uov validator reference" << (uov ? " with" : " without")
                     << " QuantumUOV";
            jtx::Env env{*this, uov ? features : features - featureQuantumUOV};
            env.close();
            auto const peer = createPeer(env);
            auto const& handler = static_cast<reduce_relay::SquelchHandler const&>(
                dynamic_cast<OverlayImpl&>(env.app().getOverlay()));

            auto const before = peer->sent().size();
            handler.squelch(signing.reference, peer->id(), std::chrono::seconds{300});
            handler.unsquelch(signing.reference, peer->id());
            BEAST_EXPECTS(
                peer->sent().size() == before + (uov ? 2 : 0), std::to_string(peer->sent().size()));

            handler.squelch(secp, peer->id(), std::chrono::seconds{300});
            BEAST_EXPECTS(
                peer->sent().size() == before + (uov ? 3 : 1), std::to_string(peer->sent().size()));

            // A peer id the overlay does not hold: no squelch is sent, for any key.
            auto const unknown = peer->id() + 1;
            auto const sent = peer->sent().size();
            handler.squelch(signing.reference, unknown, std::chrono::seconds{300});
            handler.unsquelch(signing.reference, unknown);
            handler.squelch(secp, unknown, std::chrono::seconds{300});
            handler.unsquelch(secp, unknown);
            BEAST_EXPECTS(peer->sent().size() == sent, std::to_string(peer->sent().size()));
        }
    }

    void
    testSquelchKeyForms(FeatureBitset features)
    {
        auto const reference = jtx::uovVectorKey(0).reference;
        auto const accountReference = uov::makeAccountReference(calcAccountID(reference));

        for (bool const uov : {false, true})
        {
            testcase << "A squelch names a validator by a key or a validator reference"
                     << (uov ? " with" : " without") << " QuantumUOV";
            jtx::Env env{*this, uov ? features : features - featureQuantumUOV};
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

    // A squelch of `validator` with the value `squelch` and with no duration, which the
    // handler reads as a duration of 0 seconds.
    static std::shared_ptr<protocol::TMSquelch>
    squelchWithoutDuration(PublicKey const& validator, bool squelch)
    {
        auto const m = std::make_shared<protocol::TMSquelch>();
        m->set_squelch(squelch);
        m->set_validatorpubkey(validator.data(), validator.size());
        return m;
    }

    void
    testSquelchWithoutDuration()
    {
        testcase("A squelch with no duration is charged");

        // The peer applies a squelch on its strand, which flushIo waits for.
        jtx::Env env{*this, jtx::singleThreadIo(jtx::envconfig())};
        auto const peer = createPeer(env);

        // A squelch lasts from 300 to 3600 seconds.
        peer->onMessage(squelchWithoutDuration(randomKeyPair(KeyType::Secp256k1).first, true));
        flushIo(env);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeInvalidData, peer->feeCharge().label());
    }

    void
    testUnsquelch()
    {
        testcase("The end of a squelch needs no duration");

        jtx::Env env{*this, jtx::singleThreadIo(jtx::envconfig())};
        auto const peer = createPeer(env);

        peer->onMessage(squelchWithoutDuration(randomKeyPair(KeyType::Secp256k1).first, false));
        flushIo(env);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
    }

    void
    testSquelchOwnKey()
    {
        testcase("A squelch of the validator's own key is discarded");

        jtx::Env env{*this, jtx::singleThreadIo(jtx::envconfig(jtx::validator, ""))};
        auto const own = env.app().getValidationPublicKey();
        if (!BEAST_EXPECT(own))
            return;
        auto const peer = createPeer(env);

        // The duration is not read, so the peer is not charged for it.
        peer->onMessage(squelchWithoutDuration(*own, true));
        flushIo(env);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
    }

    void
    testUovListApplied(FeatureBitset features)
    {
        testcase("A UOV publisher list is applied without QuantumUOV");
        using namespace std::chrono_literals;

        auto const& master = jtx::uovKey(0);
        auto const& signing = jtx::uovKey(1);
        auto const reference = strHex(master.reference);
        jtx::Env env{
            *this,
            jtx::envconfig([&reference](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidatorListKeys).append(reference);
                return cfg;
            }),
            features};

        auto const validator = randomKeyPair(KeyType::Secp256k1).first;
        auto const expiration = (env.timeKeeper().now() + 3600s).time_since_epoch().count();
        auto const blob = base64Encode(
            R"({"sequence":1,"expiration":)" + std::to_string(expiration) +
            R"(,"validators":[{"validation_public_key":")" + strHex(validator) + R"("}]})");

        auto const manifest = base64Encode(jtx::uovMasterManifest(master, signing, 1));
        auto const signature = jtx::uovListSignature(signing, blob);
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
    testUovManifestCost(FeatureBitset features)
    {
        testcase("An untrusted uov manifest expands each key once; an invalid one is charged");
        jtx::Env env{*this, features};
        auto const peer = createPeer(env);
        auto const& manifests = env.app().getValidatorManifests();

        // Each count is the number of signature checks with a uov key that no held manifest
        // names.
        // A secp256k1 master over a uov signing key: the check of the signing key, 1.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const before = expansionCount(env);
            sendManifest(env, peer, jtx::uovValidatorManifest(master, signing, 1));
            BEAST_EXPECT(manifests.getSigningKey(master.first) == signing.reference);
            BEAST_EXPECTS(
                expansionCount(env) - before == 1, std::to_string(expansionCount(env) - before));
        }
        // A uov master over a uov signing key: the check of the signing key and the check of
        // the master key, 1 + 1 = 2.
        {
            auto const master = jtx::randomUOVValidatorKey();
            auto const signing = jtx::randomUOVValidatorKey();
            auto const before = expansionCount(env);
            sendManifest(env, peer, jtx::uovMasterManifest(master, signing, 1));
            BEAST_EXPECT(manifests.getSigningKey(master.reference) == signing.reference);
            BEAST_EXPECTS(
                expansionCount(env) - before == 2, std::to_string(expansionCount(env) - before));
        }

        // A uov manifest whose signature does not verify costs an expansion: the sender is
        // charged for it.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = jtx::uovValidatorManifest(master, signing, 1);
            auto const charged = peer->charges().size();
            sendManifest(env, peer, withChangedByte(manifest, sfSignature));
            BEAST_EXPECT(!manifests.getSequence(master.first));
            if (BEAST_EXPECTS(
                    peer->charges().size() == charged + 1, std::to_string(peer->charges().size())))
            {
                BEAST_EXPECTS(
                    peer->charges().back() == resource::kFeeInvalidSignature,
                    peer->charges().back().label());
            }
        }

        // The master signature is checked first: a manifest whose master signature does not
        // verify expands no key, and its sender is charged.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = jtx::uovValidatorManifest(master, signing, 1);
            auto const charged = peer->charges().size();
            auto const before = expansionCount(env);
            sendManifest(env, peer, withChangedByte(manifest, sfMasterSignature));
            BEAST_EXPECT(!manifests.getSequence(master.first));
            BEAST_EXPECTS(
                expansionCount(env) - before == 0, std::to_string(expansionCount(env) - before));
            BEAST_EXPECTS(
                peer->charges().size() == charged + 1 &&
                    peer->charges().back() == resource::kFeeInvalidSignature,
                chargesText(peer->charges()));
        }

        // The entries after a uov manifest whose signature does not verify are not read: the
        // message costs one expansion and one charge.
        {
            auto const m = std::make_shared<protocol::TMManifests>();
            for (int i = 0; i < 2; ++i)
            {
                auto const master = randomKeyPair(KeyType::Secp256k1);
                auto const signing = jtx::randomUOVValidatorKey();
                m->add_list()->set_stobject(
                    withChangedByte(jtx::uovValidatorManifest(master, signing, 1), sfSignature));
            }
            auto const third = randomKeyPair(KeyType::Secp256k1);
            auto const thirdSigning = jtx::randomUOVValidatorKey();
            m->add_list()->set_stobject(jtx::uovValidatorManifest(third, thirdSigning, 1));
            auto const charged = peer->charges().size();
            auto const before = expansionCount(env);
            applyManifests(env, m, peer);
            BEAST_EXPECTS(
                expansionCount(env) - before == 1, std::to_string(expansionCount(env) - before));
            BEAST_EXPECTS(peer->charges().size() == charged + 1, chargesText(peer->charges()));
            BEAST_EXPECT(!manifests.getSequence(third.first));
        }

        // An entry that does not parse is charged once for its message, and the entries after
        // it are applied.
        {
            jtx::Account const master{"parsedMaster"};
            jtx::Account const signing{"parsedSigning"};
            auto const m = std::make_shared<protocol::TMManifests>();
            m->add_list()->set_stobject("");
            m->add_list()->set_stobject(jtx::makeManifest(master, signing, 1));
            auto const charged = peer->charges().size();
            applyManifests(env, m, peer);
            BEAST_EXPECTS(
                peer->charges().size() == charged + 1 &&
                    peer->charges().back() == resource::kFeeInvalidData,
                chargesText(peer->charges()));
            BEAST_EXPECT(manifests.getSequence(master.pk()) == 1);
        }
    }

    void
    testForgedMasterKeyForm(FeatureBitset features)
    {
        // Each manifest names a trusted master key, carries a master signature by another uov
        // key, and holds the key form of that uov key after the manifest object. No key form is
        // taken from the bytes after the object: no manifest with bytes after its fields parses,
        // and the sender is charged as for invalid data.
        jtx::Account const master{"forgedMaster", KeyType::Ed25519};
        jtx::Account const signing{"forgedSigning", KeyType::Ed25519};
        auto const& forger = jtx::uovKey(0);
        auto const revocation = std::numeric_limits<std::uint32_t>::max();
        struct Forged
        {
            std::string label;
            std::string manifest;
            std::vector<resource::Charge> charges;
        };
        for (auto const& [label, forged, charges] : {
                 Forged{
                     "A revocation with a key form after the object",
                     jtx::manifestWithKeyFormAfterObject(master.pk().slice(), forger, revocation),
                     {resource::kFeeInvalidData},
                 },
                 Forged{
                     "A new classical signing key with a key form after the object",
                     jtx::manifestWithKeyFormAfterObject(
                         master.pk().slice(), forger, 2, randomKeyPair(KeyType::Ed25519)),
                     {resource::kFeeInvalidData},
                 },
                 Forged{
                     "A new uov signing key with a key form after the object",
                     jtx::manifestWithKeyFormAfterObject(
                         master.pk().slice(), forger, 2, &jtx::uovKey(1)),
                     {resource::kFeeInvalidData},
                 },
             })
        {
            testcase << label << " is not accepted";
            jtx::Env env{*this, cappedConfig(master.pk()), features};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& manifests = env.app().getValidatorManifests();
            sendManifest(env, peer, jtx::makeManifest(master, signing, 1));
            env.close();
            BEAST_EXPECT(env.app().getValidators().trusted(signing.pk()));
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));

            sendManifest(env, peer, forged);
            env.close();
            BEAST_EXPECT(!manifests.revoked(master.pk()));
            BEAST_EXPECT(manifests.getSequence(master.pk()) == 1);
            BEAST_EXPECT(manifests.getSigningKey(master.pk()) == signing.pk());
            BEAST_EXPECT(env.app().getValidators().trusted(signing.pk()));
            BEAST_EXPECTS(peer->charges() == charges, chargesText(peer->charges()));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(!sentManifest(*other, forged));
        }
    }

    void
    testUovManifestWithoutQuantumUOV(FeatureBitset features)
    {
        testcase("A uov signing key manifest without QuantumUOV is applied and not relayed");
        // The Env adds its amendments after its first ledger is validated, so one more is
        // closed.
        jtx::Env env{*this, features};
        env.close();
        auto const peer = createPeer(env);
        auto const other = createPeer(env);
        auto const& manifests = env.app().getValidatorManifests();

        // A secp256k1 master over a uov signing key.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            auto const manifest = jtx::uovValidatorManifest(master, signing, 1);
            sendManifest(env, peer, manifest);
            BEAST_EXPECT(manifests.getSequence(master.first) == 1);
            BEAST_EXPECTS(
                uov::detail::isExpansionCached(makeSlice(signing.keyForm)), strHex(signing.seed));
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(!sentManifest(*other, manifest));
        }

        // The same kind of manifest with a signature that does not verify: its sender is
        // charged.
        {
            auto const master = randomKeyPair(KeyType::Secp256k1);
            auto const signing = jtx::randomUOVValidatorKey();
            sendManifest(
                env,
                peer,
                withChangedByte(jtx::uovValidatorManifest(master, signing, 1), sfSignature));
            BEAST_EXPECT(!manifests.getSequence(master.first));
            if (BEAST_EXPECTS(peer->charges().size() == 1, chargesText(peer->charges())))
            {
                BEAST_EXPECTS(
                    peer->charges().back() == resource::kFeeInvalidSignature,
                    peer->charges().back().label());
            }
        }
    }

    void
    testUovMasterKeyNotCached(FeatureBitset features)
    {
        testcase("A uov master key is expanded for each of its manifests");
        auto const listed = jtx::randomUOVValidatorKey();
        auto const unlisted = jtx::randomUOVValidatorKey();
        auto const listedText = strHex(listed.reference);
        jtx::Env env{
            *this,
            jtx::envconfig([&listedText](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidators).append(listedText);
                return cfg;
            }),
            features};
        auto const peer = createPeer(env);
        auto const& manifests = env.app().getValidatorManifests();

        // A held manifest keeps the expansion of its signing key, not of its master key, for
        // a listed master and for an unlisted one. The next manifest of the listed master has
        // two checks with a key that no held manifest names as its signing key: the new
        // signing key and the master key, 1 + 1 = 2. The next manifest of the unlisted master
        // comes less than 10 minutes after the first: it is refused before a check, 0.
        struct Case
        {
            jtx::UOVValidatorKey const* master;
            bool updated;
            std::uint64_t expansions;
        };
        for (auto const& c : {Case{&listed, true, 2}, Case{&unlisted, false, 0}})
        {
            auto const first = jtx::randomUOVValidatorKey();
            sendManifest(env, peer, jtx::uovMasterManifest(*c.master, first, 1));
            BEAST_EXPECTS(
                !uov::detail::isExpansionCached(makeSlice(c.master->keyForm)),
                strHex(c.master->seed));
            auto const next = jtx::randomUOVValidatorKey();
            auto const before = expansionCount(env);
            sendManifest(env, peer, jtx::uovMasterManifest(*c.master, next, 2));
            BEAST_EXPECT(
                manifests.getSigningKey(c.master->reference) ==
                (c.updated ? next.reference : first.reference));
            BEAST_EXPECTS(
                expansionCount(env) - before == c.expansions,
                std::to_string(expansionCount(env) - before));
        }
    }

    void
    testClusterUovProposal(FeatureBitset features)
    {
        testcase("A cluster peer's proposal by a uov key is signature-checked");
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const& signing = jtx::uovKey(0);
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
            features};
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
            BEAST_EXPECTS(
                peer->charges().size() == charged, std::to_string(peer->charges().size()));
        }
    }

    void
    testClusterUovProposalWithoutQuantumUOV(FeatureBitset features)
    {
        testcase("A cluster peer's proposal by a uov key is signature-checked without QuantumUOV");
        auto const nodeKey = randomKeyPair(KeyType::Secp256k1).first;
        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const& signing = jtx::uovKey(0);
        jtx::Env env{
            *this,
            jtx::envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kClusterNodes)
                    .append(toBase58(TokenType::NodePublic, nodeKey));
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, master.first));
                return cfg;
            }),
            features};
        applyUOVManifest(env, master, signing, 1);
        env.close();

        auto const peer = makeCapturePeer(env, nodeKey);
        BEAST_EXPECT(peer->cluster());

        // A signature that verifies by the held manifest: accepted, with no charge.
        {
            auto const [m, key] = uovProposal(env, signing);
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(suppressed(env, key));
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
        }

        // A forged signature in the name of the same validator: refused and charged.
        {
            auto const [m, key] = uovProposal(env, signing);
            auto sig = m->signature();
            sig[0] = static_cast<char>(sig[0] ^ 0xFF);
            m->set_signature(sig);
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            if (BEAST_EXPECTS(peer->charges().size() == 1, chargesText(peer->charges())))
            {
                BEAST_EXPECTS(
                    peer->charges().back() == resource::kFeeInvalidSignature,
                    peer->charges().back().label());
            }
        }
    }

    void
    testNewTokenBeforeListChange(FeatureBitset features)
    {
        testcase("A validation by a new token counts only once a list names its master key");
        jtx::Env env{*this, features};
        auto const peer = createPeer(env);
        auto const& master = jtx::uovKey(0);
        auto const& signing = jtx::uovKey(1);
        auto const nodeID = calcNodeID(master.reference);
        auto& validations = env.app().getValidations();

        // The manifest comes by gossip, and no list names its master key.
        sendManifest(env, peer, jtx::uovMasterManifest(master, signing, 1));
        BEAST_EXPECT(
            env.app().getValidatorManifests().getSigningKey(master.reference) == signing.reference);

        peer->onMessage(validationMessage(uovValidation(env, signing, nodeID, 3)));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECT(!env.app().getValidators().trusted(signing.reference));
        BEAST_EXPECTS(
            validations.numTrustedForLedger(UInt256{3}) == 0,
            std::to_string(validations.numTrustedForLedger(UInt256{3})));

        // The list changes: the next validation counts.
        trustValidator(env, master.reference);
        peer->onMessage(validationMessage(uovValidation(env, signing, nodeID, 4)));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            validations.numTrustedForLedger(UInt256{4}) == 1,
            std::to_string(validations.numTrustedForLedger(UInt256{4})));
    }

    void
    testManifestsSplit()
    {
        testcase("TMManifests split at the byte budget and at the entry count");
        // Five manifests of 100 bytes take 108 bytes each with framing.
        std::vector<std::string> const manifests{
            std::string(100, 'a'),
            std::string(100, 'b'),
            std::string(100, 'c'),
            std::string(100, 'd'),
            std::string(100, 'e'),
        };

        auto const counts = [this, &manifests](std::size_t budget, std::size_t maxEntries = 5) {
            std::vector<int> result;
            for (auto const& m : xrpl::detail::splitManifests(manifests, budget, maxEntries))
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
        BEAST_EXPECT(xrpl::detail::splitManifests({}, 108, 5).empty());

        // An entry count one short of the manifests, and both bounds at once. Each line above
        // has an entry count of all five.
        BEAST_EXPECT((counts(5 * 108, 4) == std::vector<int>{4, 1}));
        BEAST_EXPECT((counts(3 * 108, 2) == std::vector<int>{2, 2, 1}));

        // The order of the manifests is kept.
        auto const messages = xrpl::detail::splitManifests(manifests, 2 * 108, 5);
        std::string joined;
        for (auto const& m : messages)
        {
            for (auto const& entry : m.list())
                joined += entry.stobject().front();
        }
        BEAST_EXPECTS(joined == "abcde", joined);
    }

    void
    testLedgerKeyForm(FeatureBitset features)
    {
        for (bool const proposal : {false, true})
        {
            testcase << "A " << (proposal ? "proposal" : "validation")
                     << " by a reference verifies from the ledger";
            jtx::Env env{*this, manifestConfig(), features};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);
            auto const& master = jtx::uovKey(0);
            auto const& signing = jtx::uovKey(1);
            jtx::fundMasterAccount(env, master.reference);
            {
                auto const result =
                    jtx::submitManifest(
                        env, jtx::uovMasterManifest(master, signing, 1))[jss::engine_result]
                        .asString();
                BEAST_EXPECTS(result == "tesSUCCESS", result);
            }
            env.close();

            // Trusted after the closes, and no manifest is gossiped: the key form is only in the
            // last validated ledger.
            trustValidator(env, master.reference);
            BEAST_EXPECT(env.app().getValidators().trusted(master.reference));
            auto& manifests = env.app().getValidatorManifests();
            BEAST_EXPECT(!manifests.getSigningKeyForm(signing.reference));

            // The first message misses: it is dropped, and a job applies the trusted copies of
            // the ledger. The second message verifies with the key form the job applied.
            auto const twice = [&](auto const& first, auto const& second) {
                peer->onMessage(first);
                BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
                BEAST_EXPECT(manifests.getSigningKeyForm(signing.reference));
                peer->onMessage(second);
                env.app().getJobQueue().rendezvous();
            };
            if (proposal)
            {
                auto const [m, key] = uovProposal(env, signing);
                twice(m, m);
                BEAST_EXPECT(suppressed(env, key));
            }
            else
            {
                // The server holds the key of a validation before it reads the validation, so
                // a copy of the dropped validation is a duplicate. The second message is the
                // next validation of the key.
                auto const nodeID = calcNodeID(master.reference);
                twice(
                    validationMessage(uovValidation(env, signing, nodeID)),
                    validationMessage(uovValidation(env, signing, nodeID, 4)));
                BEAST_EXPECT(relayedFor(env, *other, signing.reference));
            }
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
            BEAST_EXPECT(std::ranges::none_of(peer->charges(), [](auto const& c) {
                return c == resource::kFeeInvalidSignature;
            }));
            BEAST_EXPECT(manifests.getSigningKeyForm(signing.reference));
            BEAST_EXPECTS(
                manifests.getMasterKey(signing.reference) == master.reference,
                strHex(manifests.getMasterKey(signing.reference)));
        }
    }

    void
    testLedgerKeyFormBeforePublication(FeatureBitset features)
    {
        testcase("A validation before its SetManifest is validated is dropped, not charged");
        jtx::Env env{*this, manifestConfig(), features};
        auto const peer = createPeer(env);
        auto const other = createPeer(env);
        auto const& master = jtx::uovKey(0);
        auto const& signing = jtx::uovKey(1);
        jtx::fundMasterAccount(env, master.reference);
        trustValidator(env, master.reference);

        // In the open ledger only.
        {
            auto const result =
                jtx::submitManifest(
                    env, jtx::uovMasterManifest(master, signing, 1))[jss::engine_result]
                    .asString();
            BEAST_EXPECTS(result == "tesSUCCESS", result);
        }

        auto const nodeID = calcNodeID(master.reference);
        peer->onMessage(validationMessage(uovValidation(env, signing, nodeID)));
        BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());

        // Once validated, the job the next miss adds applies the manifest, and the validation
        // after it is accepted. A copy of a dropped validation is a duplicate, so each message
        // is a new validation of the key.
        env.close();
        peer->onMessage(validationMessage(uovValidation(env, signing, nodeID, 4)));
        BEAST_EXPECT(!relayedFor(env, *other, signing.reference));
        BEAST_EXPECT(env.app().getValidatorManifests().getSigningKeyForm(signing.reference));
        peer->onMessage(validationMessage(uovValidation(env, signing, nodeID, 5)));
        BEAST_EXPECT(relayedFor(env, *other, signing.reference));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().label());
    }

    void
    testManifestStream(FeatureBitset features)
    {
        testcase("The manifests stream sends each accepted manifest to its live subscribers");
        using namespace std::chrono_literals;
        auto const& master = jtx::uovVectorKey(1);
        auto const& signing = jtx::uovVectorKey(0);
        std::string const masterText{
            "F26BB522B78F04B7E2DBEFE83145400073D10DD4231360F2DE0B7713B332CE9CE4"};
        std::string const signingText{
            "F2F10881923F92FF762D348289F532EEA5EA4E74CA885EFE128E40040BDC100DA7"};

        jtx::Env env{*this, features};
        auto const peer = createPeer(env);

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
            sendManifest(env, peer, jtx::uovMasterManifest(master, signing, 1, domain));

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
            sendManifest(env, peer, jtx::uovMasterRevocation(master));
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
                        sendManifest(env, peer, jtx::makeManifest(classical, classicalSigning, 1));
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
    testManifestsUntrustedCap(FeatureBitset features)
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
            features,
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        auto const peer = createPeer(env);
        auto const other = createPeer(env);
        auto const& manifests = env.app().getValidatorManifests();

        // A manifest with no uov key whose signature does not verify: not applied, charged
        // once, not relayed; the entry after it is not read.
        {
            auto const forgedPeer = createPeer(env);
            jtx::Account const master{"forgedMaster", KeyType::Ed25519};
            jtx::Account const signing{"forgedSigning", KeyType::Ed25519};
            jtx::Account const afterMaster{"afterForgedMaster", KeyType::Ed25519};
            jtx::Account const afterSigning{"afterForgedSigning", KeyType::Ed25519};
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
            m->add_list()->set_stobject(jtx::makeManifest(afterMaster, afterSigning, 1));
            applyManifests(env, m, forgedPeer);
            BEAST_EXPECT(!manifests.getSequence(master.pk()));
            BEAST_EXPECT(!manifests.getSequence(afterMaster.pk()));
            BEAST_EXPECTS(
                forgedPeer->charges() ==
                    std::vector<resource::Charge>{resource::kFeeInvalidSignature},
                chargesText(forgedPeer->charges()));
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
        applyManifests(env, m, peer);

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

        // The other peer gets the manifest of the listed validator in one message. The
        // cache holds the untrusted manifests in probation, and the server relays none.
        if (!BEAST_EXPECTS(other->sent().size() == 1, std::to_string(other->sent().size())))
            return;
        auto const relayed = manifestsOf(other->sent().front());
        BEAST_EXPECT(relayed);
        if (!relayed)
            return;
        BEAST_EXPECTS(relayed->list_size() == 1, std::to_string(relayed->list_size()));
        BEAST_EXPECT(holds(*relayed, trustedManifest));
        BEAST_EXPECT(!holds(*relayed, m->list(50).stobject()));
    }

    void
    testManifestsEntryBound(FeatureBitset features)
    {
        testcase("TMManifests with more entries than the two configured counts is refused");
        // The default counts are 300 trusted and 300 untrusted manifests.
        struct Case
        {
            bool uov;
            int entries;
            bool applied;
        };
        for (auto const& c :
             {Case{true, 601, false}, Case{false, 601, false}, Case{true, 600, true}})
        {
            jtx::Env env{*this, c.uov ? features : features - featureQuantumUOV};
            auto const peer = createPeer(env);
            auto const& manifests = env.app().getValidatorManifests();
            jtx::Account const master{"boundMaster"};
            jtx::Account const signing{"boundSigning"};
            auto const manifest = jtx::makeManifest(master, signing, 1);

            auto const m = std::make_shared<protocol::TMManifests>();
            for (int i = 0; i < c.entries; ++i)
                m->add_list()->set_stobject(manifest);
            peer->onMessage(m);
            auto const charge = peer->feeCharge();
            env.app().getJobQueue().rendezvous();

            auto const sequence = manifests.getSequence(master.pk());
            if (c.applied)
            {
                BEAST_EXPECTS(sequence == 1u, sequence ? std::to_string(*sequence) : "none");
            }
            else
            {
                BEAST_EXPECTS(charge == resource::kFeeInvalidData, charge.toString());
                BEAST_EXPECTS(!sequence, sequence ? std::to_string(*sequence) : "none");
            }
        }
    }

    void
    testGetManifestsMessages(FeatureBitset features)
    {
        testcase("The manifests sent to a peer hold each listed one and a bounded count of others");
        jtx::Account const trusted{"trusted", KeyType::Ed25519};
        jtx::Account const trustedSigning{"trustedSigning", KeyType::Ed25519};
        jtx::Account const trustedNext{"trustedNext", KeyType::Ed25519};
        jtx::Env env{*this, cappedConfig(trusted.pk()), features};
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
        auto const trustedDisposition = apply(trustedManifest);
        BEAST_EXPECTS(
            trustedDisposition == ManifestDisposition::Accepted, to_string(trustedDisposition));
        for (int i = 0; i < 51; ++i)
        {
            jtx::Account const master{"capMaster" + std::to_string(i), KeyType::Ed25519};
            jtx::Account const signing{"capSigning" + std::to_string(i), KeyType::Ed25519};
            auto const disposition = apply(jtx::makeManifest(master, signing, 1));
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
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
        if (!BEAST_EXPECTS(second.size() == 1, std::to_string(second.size())))
            return;
        BEAST_EXPECT(second.front() == first.front());

        // A new manifest of the listed validator: a new message that holds it.
        auto const nextManifest = jtx::makeManifest(trusted, trustedNext, 2);
        auto const nextDisposition = apply(nextManifest);
        BEAST_EXPECTS(nextDisposition == ManifestDisposition::Accepted, to_string(nextDisposition));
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
    testManifestsSentEntryBound(FeatureBitset features)
    {
        testcase("The manifests sent to a peer are split at the two configured counts");
        // The two counts are 50 each. The cache holds 50 unlisted manifests in each case.
        struct Case
        {
            int listed;
            std::size_t messages;
        };
        for (auto const& c : {Case{50, 1}, Case{51, 2}})
        {
            auto const set = entryBoundManifests(c.listed);

            std::vector<protocol::TMManifests> sent;
            {
                jtx::Env env{*this, entryBoundConfig(set.masters), features};
                auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());
                auto const apply = [&](std::string const& manifest) {
                    auto m = deserializeManifest(manifest);
                    if (!BEAST_EXPECT(m))
                        return;
                    auto const disposition = env.app().getValidatorManifests().applyManifest(
                        std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
                    BEAST_EXPECTS(
                        disposition == ManifestDisposition::Accepted, to_string(disposition));
                };
                std::ranges::for_each(set.listed, apply);
                std::ranges::for_each(set.unlisted, apply);
                sent = boundedManifestsOf(overlay.getManifestsMessages());
            }
            BEAST_EXPECTS(sent.size() == c.messages, std::to_string(sent.size()));
            auto const held = heldCount(sent, set.listed);
            BEAST_EXPECTS(held == c.listed, std::to_string(held));

            // A server with the same counts takes each message with no charge.
            jtx::Env env{*this, entryBoundConfig(set.masters), features};
            auto const peer = createPeer(env);
            for (auto const& m : sent)
                peer->onMessage(std::make_shared<protocol::TMManifests>(m));
            auto const charge = peer->feeCharge();
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(charge == resource::kFeeTrivialPeer, charge.toString());
            BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
            auto const& manifests = env.app().getValidatorManifests();
            auto const applied =
                std::ranges::count_if(set.masters, [&manifests](jtx::Account const& master) {
                    return manifests.getSequence(master.pk()) == 1u;
                });
            BEAST_EXPECTS(applied == c.listed, std::to_string(applied));
        }
    }

    void
    testManifestsRelayEntryBound(FeatureBitset features)
    {
        testcase("The manifests relayed to a peer are split at the two configured counts");
        // The two counts are 50 each, so a message holds at most 100 entries. The received
        // message holds 50 unlisted manifests in each case. The cache holds them in probation,
        // and the server relays the listed manifests only.
        struct Case
        {
            int listed;
            std::size_t messages;
        };
        for (auto const& c : {Case{100, 1}, Case{101, 2}})
        {
            auto const set = entryBoundManifests(c.listed);
            jtx::Env env{*this, entryBoundConfig(set.masters), features};
            auto const peer = createPeer(env);
            auto const other = createPeer(env);

            auto const m = std::make_shared<protocol::TMManifests>();
            for (auto const& manifest : set.listed)
                m->add_list()->set_stobject(manifest);
            for (auto const& manifest : set.unlisted)
                m->add_list()->set_stobject(manifest);
            applyManifests(env, m, peer);

            BEAST_EXPECTS(peer->charges().empty(), std::to_string(peer->charges().size()));
            auto const relayed = boundedManifestsOf(other->sent());
            BEAST_EXPECTS(relayed.size() == c.messages, std::to_string(relayed.size()));
            auto const held = heldCount(relayed, set.listed);
            BEAST_EXPECTS(held == c.listed, std::to_string(held));
        }
    }

    void
    testGetManifestsMessagesUov(FeatureBitset features)
    {
        testcase("The manifests sent to a peer hold one with a uov key only with QuantumUOV");
        jtx::Account const classicalMaster{"classicalMaster", KeyType::Ed25519};
        jtx::Account const classicalSigning{"classicalSigning", KeyType::Ed25519};
        jtx::Env env{*this, features};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());

        auto const classical = jtx::makeManifest(classicalMaster, classicalSigning, 1);
        auto const uovManifest =
            jtx::uovValidatorManifest(randomKeyPair(KeyType::Secp256k1), jtx::uovVectorKey(0), 1);
        for (auto const& manifest : {classical, uovManifest})
        {
            auto parsed = deserializeManifest(manifest);
            if (!BEAST_EXPECT(parsed))
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                std::move(*parsed), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));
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

    void
    testWithFeats(FeatureBitset features)
    {
        testUOVProposalShape();
        testUOVManifests(features);
        testUOVMasterManifest(features);
        testUOVValidation(features);
        testUOVProposal(features);
        testUOVSquelch(features);
        testSquelchKeyForms(features);
        testManifestsSplit();
        testUovManifestCost(features);
        testForgedMasterKeyForm(features);
        testClusterUovProposal(features);
        testNewTokenBeforeListChange(features);
        testUovMasterKeyNotCached(features);
        testLedgerKeyForm(features);
        testLedgerKeyFormBeforePublication(features);
        testManifestStream(features);
        testManifestsUntrustedCap(features);
        testManifestsEntryBound(features);
        testGetManifestsMessages(features);
        testManifestsSentEntryBound(features);
        testManifestsRelayEntryBound(features);
    }

public:
    void
    run() override
    {
        auto const all = jtx::testableAmendments();
        testWithFeats(all);
        testUovListApplied(all - featureQuantumUOV);
        testUovManifestWithoutQuantumUOV(all - featureQuantumUOV);
        testClusterUovProposalWithoutQuantumUOV(all - featureQuantumUOV);
        testGetManifestsMessagesUov(all - featureQuantumUOV);
        testSquelchWithoutDuration();
        testUnsquelch();
        testSquelchOwnKey();
    }
};

BEAST_DEFINE_TESTSUITE(UOVPeerGate, overlay, xrpl);

}  // namespace xrpl::test
