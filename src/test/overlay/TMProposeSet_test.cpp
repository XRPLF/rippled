#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Cluster.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <xrpl.pb.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

// The paths of the proposal handler that do not depend on the key type. The
// suite UOVPeerGate has the cases for a uov validator reference.
class TMProposeSet_test : public beast::unit_test::Suite
{
    using Charges = std::vector<resource::Charge>;
    using Keys = std::pair<PublicKey, SecretKey>;

    // A proposal message and the key the HashRouter suppresses it by.
    struct Proposal
    {
        std::shared_ptr<protocol::TMProposeSet> message;
        UInt256 suppression;
    };

    // A config that sets how the server relays a proposal of a validator it
    // does not trust: 1 relays it, 0 does not, -1 drops it on receipt.
    static std::unique_ptr<Config>
    relayUntrusted(int value)
    {
        return envconfig([value](std::unique_ptr<Config> cfg) {
            cfg->relayUntrustedProposals = value;
            return cfg;
        });
    }

    // A proposal signed by the secp256k1 key pair `keys`.
    static Proposal
    makeProposal(Env& env, Keys const& keys)
    {
        UInt256 const proposeHash{1};
        UInt256 const prevLedger{2};
        NetClock::time_point const closeTime = env.app().getTimeKeeper().closeTime();
        RCLCxPeerPos::Proposal const proposal{
            prevLedger, 0, proposeHash, closeTime, closeTime, calcNodeID(keys.first)};
        auto const sig = signDigest(keys.first, keys.second, proposal.signingHash());

        auto const m = std::make_shared<protocol::TMProposeSet>();
        m->set_proposeseq(0);
        m->set_currenttxhash(proposeHash.data(), proposeHash.size());
        m->set_previousledger(prevLedger.data(), prevLedger.size());
        m->set_nodepubkey(keys.first.data(), keys.first.size());
        m->set_closetime(closeTime.time_since_epoch().count());
        m->set_signature(sig.data(), sig.size());
        return {
            .message = m,
            .suppression = proposalUniqueId(
                proposeHash,
                prevLedger,
                0,
                closeTime,
                keys.first.slice(),
                Slice(sig.data(), sig.size()))};
    }

    void
    testBadHashes()
    {
        testcase("A hash of the wrong size is charged as a malformed request");

        // The position hash, then the previous ledger hash, of 31 bytes.
        for (bool const position : {true, false})
        {
            // The log text is not checked. The sink is at Trace so that every
            // log statement of the handler runs.
            std::string logs;
            Env env{
                *this,
                relayUntrusted(1),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Trace};
            auto const peer = makeCapturePeer(env);
            auto const other = makeCapturePeer(env);
            auto const keys = randomKeyPair(KeyType::Secp256k1);

            auto const proposal = makeProposal(env, keys);
            std::string const shortHash(31, 'x');
            if (position)
            {
                proposal.message->set_currenttxhash(shortHash);
            }
            else
            {
                proposal.message->set_previousledger(shortHash);
            }

            peer->onMessage(proposal.message);
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeMalformedRequest, peer->feeCharge().toString());
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 0,
                std::to_string(relayCount(env, *other, keys.first)));
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        }
    }

    void
    testBadSignatureSize()
    {
        testcase("A signature of the wrong size for the key type is charged");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        // A secp256k1 signature has 64 to 72 bytes.
        auto const proposal = makeProposal(env, keys);
        proposal.message->set_signature(std::string(63, 'x'));

        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            peer->feeCharge() == resource::kFeeInvalidSignature, peer->feeCharge().toString());
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testUntrustedDropped()
    {
        testcase("An untrusted proposal is dropped when the config says so");

        std::string logs;
        Env env{
            *this,
            relayUntrusted(-1),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        auto const proposal = makeProposal(env, keys);
        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(!suppressed(env, proposal.suppression));
    }

    void
    testDuplicate()
    {
        testcase("A proposal sent twice is checked once");

        // The default config does not relay an untrusted proposal, so the
        // second message is a duplicate of one that was not relayed.
        {
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            auto const peer = makeCapturePeer(env);
            auto const other = makeCapturePeer(env);
            auto const keys = randomKeyPair(KeyType::Secp256k1);

            auto const proposal = makeProposal(env, keys);
            peer->onMessage(proposal.message);
            env.app().getJobQueue().rendezvous();
            peer->onMessage(proposal.message);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 0,
                std::to_string(relayCount(env, *other, keys.first)));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
            BEAST_EXPECT(suppressed(env, proposal.suppression));
        }

        // The server relays an untrusted proposal, so the second message is
        // a duplicate of one that was relayed. It is not relayed again.
        {
            std::string logs;
            Env env{
                *this,
                relayUntrusted(1),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Trace};
            auto const peer = makeCapturePeer(env);
            auto const other = makeCapturePeer(env);
            auto const keys = randomKeyPair(KeyType::Secp256k1);

            auto const proposal = makeProposal(env, keys);
            peer->onMessage(proposal.message);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 1,
                std::to_string(relayCount(env, *other, keys.first)));

            peer->onMessage(proposal.message);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 1,
                std::to_string(relayCount(env, *other, keys.first)));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        }
    }

    void
    testUntrustedLoaded()
    {
        testcase("An untrusted proposal is dropped while the server is loaded");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        env.app().getFeeTrack().raiseLocalFee();
        BEAST_EXPECT(env.app().getFeeTrack().isLoadedLocal());

        auto const proposal = makeProposal(env, keys);
        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(suppressed(env, proposal.suppression));
    }

    void
    testDiverged()
    {
        testcase("An untrusted proposal from a diverged peer is dropped");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        // The peer's ledger is compared only with a validated ledger that is
        // less than 2 minutes old.
        env.close();
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        divergePeer(env, *peer);

        auto const proposal = makeProposal(env, keys);
        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(suppressed(env, proposal.suppression));
    }

    void
    testUntrustedNotRelayed()
    {
        testcase("An untrusted proposal is checked and not relayed");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        auto const proposal = makeProposal(env, keys);
        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(suppressed(env, proposal.suppression));
    }

    void
    testClusterUntrusted()
    {
        testcase("An untrusted proposal from a cluster peer is relayed");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        PublicKey const memberKey = randomKeyPair(KeyType::Secp256k1).first;
        BEAST_EXPECT(env.app().getCluster().update(memberKey, "member"));
        auto const peer = makeCapturePeer(env, memberKey);
        BEAST_EXPECT(peer->cluster());
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        auto const proposal = makeProposal(env, keys);
        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 1,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(suppressed(env, proposal.suppression));
    }

    void
    testForgedFromPeer()
    {
        testcase("A proposal whose signature does not verify is charged");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        // One bit of the last signature byte changes. The size of the
        // signature stays valid for the key type.
        auto const proposal = makeProposal(env, keys);
        auto sig = proposal.message->signature();
        sig.back() ^= 1;
        proposal.message->set_signature(sig);

        peer->onMessage(proposal.message);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeInvalidSignature},
            chargesText(peer->charges()));
    }

    void
    testPeerGoneBeforeCheck()
    {
        testcase("A proposal is not checked after its peer is gone");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const proposal = makeProposal(env, keys);

        // The job that checks the proposal waits while the peer goes.
        JobQueueHold hold{env};
        peer->onMessage(proposal.message);
        std::weak_ptr<CapturePeer> const gone = peer;
        peer.reset();
        BEAST_EXPECT(gone.expired());

        hold.release();
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECT(suppressed(env, proposal.suppression));
    }

    void
    testRelayedBeforeCheck()
    {
        testcase("A proposal that was relayed before its check is not relayed again");

        std::string logs;
        Env env{
            *this, relayUntrusted(1), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const proposal = makeProposal(env, keys);

        // The job that checks the proposal waits while the router marks the
        // proposal as relayed.
        JobQueueHold hold{env};
        peer->onMessage(proposal.message);
        BEAST_EXPECT(env.app().getHashRouter().shouldRelay(proposal.suppression).has_value());

        hold.release();
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    run() override
    {
        testBadHashes();
        testBadSignatureSize();
        testUntrustedDropped();
        testDuplicate();
        testUntrustedLoaded();
        testDiverged();
        testUntrustedNotRelayed();
        testClusterUntrusted();
        testForgedFromPeer();
        testPeerGoneBeforeCheck();
        testRelayedBeforeCheck();
    }
};

BEAST_DEFINE_TESTSUITE(TMProposeSet, overlay, xrpl);

}  // namespace xrpl::test
