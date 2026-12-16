#include <test/jtx/Env.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/OverlayImpl.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <memory>
#include <string>

namespace xrpl::test {

// Drives PeerImp::onMessage(TMProposeSet) directly to pin the check of a
// proposal's key type and signature size, which runs before any other check,
// and the manifest intake queue of OverlayImpl to pin the size bound and the
// parse of a manifests message.
class ValidatorKeyShape_test : public beast::unit_test::Suite
{
    static std::shared_ptr<protocol::TMProposeSet>
    makeProposal(PublicKey const& key, std::size_t signatureSize, std::size_t hashSize)
    {
        auto m = std::make_shared<protocol::TMProposeSet>();
        m->set_proposeseq(0);
        m->set_closetime(0);
        m->set_nodepubkey(key.data(), key.size());
        m->set_signature(std::string(signatureSize, '\x30'));
        m->set_currenttxhash(std::string(hashSize, '\x01'));
        m->set_previousledger(std::string(hashSize, '\x02'));
        return m;
    }

    void
    testProposalShape()
    {
        testcase("Proposal key type and signature size");
        using namespace jtx;

        auto const secp256k1 =
            generateKeyPair(KeyType::Secp256k1, generateSeed("masterpassphrase")).first;
        auto const ed25519 =
            generateKeyPair(KeyType::Ed25519, generateSeed("masterpassphrase")).first;

        // The hashes of a refused proposal are well formed, so the key and
        // signature check is the only one that can refuse it. The hashes of
        // an accepted shape are malformed, so the check that follows refuses
        // it at once, with a different charge.
        struct Case
        {
            PublicKey const& key;
            std::size_t signatureSize;
            bool accepted;
        };
        Case const cases[] = {
            {.key = secp256k1, .signatureSize = 63, .accepted = false},
            {.key = secp256k1, .signatureSize = 64, .accepted = true},
            {.key = secp256k1, .signatureSize = 72, .accepted = true},
            {.key = secp256k1, .signatureSize = 73, .accepted = false},
            {.key = ed25519, .signatureSize = 64, .accepted = false},
            {.key = ed25519, .signatureSize = 72, .accepted = false},
        };

        for (auto const& c : cases)
        {
            Env env{*this};
            auto const peer = makeCapturePeer(env);

            peer->onMessage(makeProposal(
                c.key, c.signatureSize, c.accepted ? UInt256::kBytes - 1 : UInt256::kBytes));

            auto const& expected =
                c.accepted ? resource::kFeeMalformedRequest : resource::kFeeInvalidSignature;
            BEAST_EXPECTS(peer->feeCharge() == expected, peer->feeCharge().label());
        }
    }

    void
    testManifestsMessage()
    {
        testcase("Manifests message");
        using namespace jtx;

        // Without QuantumUOV, with the default counts: 600 manifests of 358
        // bytes, each with 8 bytes of framing.
        {
            Env env{*this, testableAmendments() - featureQuantumUOV};
            auto const peer = makeCapturePeer(env);
            BEAST_EXPECTS(
                peer->maxManifestsMessageSize() == 219'600,
                std::to_string(peer->maxManifestsMessageSize()));
        }

        Env env{*this};
        auto const peer = makeCapturePeer(env);

        // With QuantumUOV a message is bounded by its bytes.
        BEAST_EXPECTS(
            peer->maxManifestsMessageSize() == kMaxManifestsMessageBytes,
            std::to_string(peer->maxManifestsMessageSize()));

        auto const master = generateKeyPair(KeyType::Ed25519, generateSeed("master"));
        auto const signing = generateKeyPair(KeyType::Secp256k1, generateSeed("signing"));

        // An entry that is not a manifest is skipped; the manifest after it
        // is applied.
        auto const m = std::make_shared<protocol::TMManifests>();
        m->add_list()->set_stobject("not a manifest");
        m->add_list()->set_stobject(
            makeManifest(master.first, master.second, signing.first, signing.second, 1));
        // The overlay queues the message and a job applies it.
        dynamic_cast<OverlayImpl&>(env.app().getOverlay())
            .enqueueManifests(m, peer, m->SpaceUsedLong());
        env.app().getJobQueue().rendezvous();

        BEAST_EXPECT(
            env.app().getValidatorManifests().getSigningKey(master.first) == signing.first);
    }

public:
    void
    run() override
    {
        testProposalShape();
        testManifestsMessage();
    }
};

BEAST_DEFINE_TESTSUITE(ValidatorKeyShape, overlay, xrpl);

}  // namespace xrpl::test
