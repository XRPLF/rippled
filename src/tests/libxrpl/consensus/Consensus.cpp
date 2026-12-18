#include <xrpl/consensus/Consensus.h>

#include <tests/libxrpl/csf/Peer.h>
#include <tests/libxrpl/csf/PeerGroup.h>
#include <tests/libxrpl/csf/Sim.h>
#include <tests/libxrpl/csf/SimTime.h>
#include <tests/libxrpl/csf/Tx.h>
#include <tests/libxrpl/csf/Validation.h>
#include <tests/libxrpl/csf/collectors.h>
#include <tests/libxrpl/csf/events.h>
#include <tests/libxrpl/csf/random.h>
#include <tests/libxrpl/csf/submitters.h>
#include <tests/libxrpl/helpers/TestSink.h>

#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/consensus/ConsensusParms.h>
#include <xrpl/consensus/ConsensusTypes.h>
#include <xrpl/consensus/DisputedTx.h>
#include <xrpl/ledger/LedgerTiming.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

namespace {

beast::Journal
journal()
{
    return beast::Journal{TestSink::instance()};
}

bool
shouldCloseLedger(
    bool anyTransactions,
    std::size_t prevProposers,
    std::size_t proposersClosed,
    std::size_t proposersValidated,
    std::chrono::milliseconds prevRoundTime,
    std::chrono::milliseconds timeSincePrevClose,
    std::chrono::milliseconds openTime,
    std::chrono::milliseconds idleInterval,
    ConsensusParms const& parms,
    std::unique_ptr<std::stringstream> const& clog = {})
{
    return xrpl::shouldCloseLedger(
        anyTransactions,
        prevProposers,
        proposersClosed,
        proposersValidated,
        prevRoundTime,
        timeSincePrevClose,
        openTime,
        idleInterval,
        parms,
        journal(),
        clog);
}

ConsensusState
checkConsensus(
    std::size_t prevProposers,
    std::size_t currentProposers,
    std::size_t currentAgree,
    std::size_t currentFinished,
    std::chrono::milliseconds previousAgreeTime,
    std::chrono::milliseconds currentAgreeTime,
    bool stalled,
    ConsensusParms const& parms,
    bool proposing,
    std::unique_ptr<std::stringstream> const& clog = {})
{
    return xrpl::checkConsensus(
        prevProposers,
        currentProposers,
        currentAgree,
        currentFinished,
        previousAgreeTime,
        currentAgreeTime,
        stalled,
        parms,
        proposing,
        journal(),
        clog);
}

using CsfDisputedTx = DisputedTx<csf::Tx, csf::PeerID>;

CsfDisputedTx
makeDisputedTx(csf::Tx tx, bool ourVote, std::size_t numPeers)
{
    return CsfDisputedTx{tx, ourVote, numPeers, journal()};
}

bool
isStalled(
    CsfDisputedTx const& dispute,
    ConsensusParms const& parms,
    bool proposing,
    int peersUnchanged,
    std::unique_ptr<std::stringstream> const& clog)
{
    return dispute.stalled(parms, proposing, peersUnchanged, journal(), clog);
}

// Invasively disconnects network at bad times to cause splits
struct Disruptor
{
    csf::PeerGroup& network;
    csf::PeerGroup& groupCfast;
    csf::PeerGroup& groupCsplit;
    csf::SimDuration delay;
    bool reconnected = false;

    Disruptor(csf::PeerGroup& net, csf::PeerGroup& c, csf::PeerGroup& split, csf::SimDuration d)
        : network(net), groupCfast(c), groupCsplit(split), delay(d)
    {
    }

    template <class E>
    void
    on(csf::PeerID, csf::SimTime, E const&)
    {
    }

    void
    on(csf::PeerID who, csf::SimTime, csf::FullyValidateLedger const& e)
    {
        using namespace std::chrono;
        // As soon as the fastC node fully validates C, disconnect
        // ALL c nodes from the network. The fast C node needs to disconnect
        // as well to prevent it from relaying the validations it did see
        if (who == groupCfast[0]->id && e.ledger.seq() == csf::Ledger::Seq{2})
        {
            network.disconnect(groupCsplit);
            network.disconnect(groupCfast);
        }
    }

    void
    on(csf::PeerID who, csf::SimTime, csf::AcceptLedger const& e)
    {
        // As soon as anyone generates a child of B or C, reconnect the
        // network so those validations make it through
        if (!reconnected && e.ledger.seq() == csf::Ledger::Seq{3})
        {
            reconnected = true;
            network.connect(groupCsplit, delay);
        }
    }
};

// This will remove the ledgerAccept delay used to
// initially create the slow vs. fast validator groups.
struct UndoDelay
{
    csf::PeerGroup& g;

    UndoDelay(csf::PeerGroup& a) : g(a)
    {
    }

    template <class E>
    void
    on(csf::PeerID, csf::SimTime, E const&)
    {
    }

    void
    on(csf::PeerID who, csf::SimTime, csf::AcceptLedger const& e)
    {
        for (csf::Peer* p : g)
        {
            if (p->id == who)
                p->delays.ledgerAccept = std::chrono::seconds{0};
        }
    }
};

/**
 * Run consensus until every peer in `peers` closes `ledgers` more ledgers, or
 * until `limit` of simulated time passes. Sim::run has no time limit, so it
 * never returns if consensus stalls.
 *
 * @param sim The simulation to run.
 * @param peers The peers that must close the ledgers. Include every peer of
 *     `sim`, or the others keep running without a target.
 * @param ledgers The number of additional ledgers each peer must close.
 * @param limit The most simulated time to run.
 * @return `true` if every peer closed the ledgers within `limit`.
 */
bool
runBounded(csf::Sim& sim, csf::PeerGroup const& peers, int ledgers, csf::SimDuration limit)
{
    for (csf::Peer* peer : peers)
    {
        peer->targetLedgers = peer->completedLedgers + ledgers;
        peer->start();
    }
    auto const reached = [&peers] {
        return std::ranges::all_of(peers, [](csf::Peer const* peer) {
            return peer->completedLedgers >= peer->targetLedgers;
        });
    };
    auto const deadline = sim.scheduler.now() + limit;
    sim.scheduler.stepWhile([&] { return !reached() && sim.scheduler.now() < deadline; });
    return reached();
}

}  // namespace

TEST(ConsensusTest, should_close_ledger)
{
    using namespace std::chrono_literals;
    SCOPED_TRACE("should close ledger");

    // Use default parameters
    ConsensusParms const p{};

    // Bizarre times forcibly close
    EXPECT_TRUE(shouldCloseLedger(true, 10, 10, 10, -10s, 10s, 1s, 1s, p));
    EXPECT_TRUE(shouldCloseLedger(true, 10, 10, 10, 100h, 10s, 1s, 1s, p));
    EXPECT_TRUE(shouldCloseLedger(true, 10, 10, 10, 10s, 100h, 1s, 1s, p));

    // Rest of network has closed
    EXPECT_TRUE(shouldCloseLedger(true, 10, 3, 5, 10s, 10s, 10s, 10s, p));

    // No transactions means wait until end of internval
    EXPECT_TRUE(!shouldCloseLedger(false, 10, 0, 0, 1s, 1s, 1s, 10s, p));
    EXPECT_TRUE(shouldCloseLedger(false, 10, 0, 0, 1s, 10s, 1s, 10s, p));

    // Enforce minimum ledger open time
    EXPECT_TRUE(!shouldCloseLedger(true, 10, 0, 0, 10s, 10s, 1s, 10s, p));

    // Don't go too much faster than last time
    EXPECT_TRUE(!shouldCloseLedger(true, 10, 0, 0, 10s, 10s, 3s, 10s, p));

    EXPECT_TRUE(shouldCloseLedger(true, 10, 0, 0, 10s, 10s, 10s, 10s, p));
}

TEST(ConsensusTest, check_consensus)
{
    using namespace std::chrono_literals;
    SCOPED_TRACE("check consensus");

    // Use default parameters
    ConsensusParms const p{};

    ///////////////
    // Disputes still in doubt
    //
    // Not enough time has elapsed
    EXPECT_TRUE(ConsensusState::No == checkConsensus(10, 2, 2, 0, 3s, 2s, false, p, true));

    // If not enough peers have proposed, ensure
    // more time for proposals
    EXPECT_TRUE(ConsensusState::No == checkConsensus(10, 2, 2, 0, 3s, 4s, false, p, true));

    // Enough time has elapsed and we all agree
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(10, 2, 2, 0, 3s, 10s, false, p, true));

    // Enough time has elapsed and we don't yet agree
    EXPECT_TRUE(ConsensusState::No == checkConsensus(10, 2, 1, 0, 3s, 10s, false, p, true));

    // Our peers have moved on
    // Enough time has elapsed and we all agree
    EXPECT_TRUE(ConsensusState::MovedOn == checkConsensus(10, 2, 1, 8, 3s, 10s, false, p, true));

    // If no peers, don't agree until time has passed.
    EXPECT_TRUE(ConsensusState::No == checkConsensus(0, 0, 0, 0, 3s, 10s, false, p, true));

    // Agree if no peers and enough time has passed.
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(0, 0, 0, 0, 3s, 16s, false, p, true));

    // Expire if too much time has passed without agreement
    EXPECT_TRUE(ConsensusState::Expired == checkConsensus(10, 8, 1, 0, 1s, 19s, false, p, true));

    ///////////////
    // Stalled
    //
    // Not enough time has elapsed
    EXPECT_TRUE(ConsensusState::No == checkConsensus(10, 2, 2, 0, 3s, 2s, true, p, true));

    // If not enough peers have proposed, ensure
    // more time for proposals
    EXPECT_TRUE(ConsensusState::No == checkConsensus(10, 2, 2, 0, 3s, 4s, true, p, true));

    // Enough time has elapsed and we all agree
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(10, 2, 2, 0, 3s, 10s, true, p, true));

    // Enough time has elapsed and we don't yet agree, but there's nothing
    // left to dispute
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(10, 2, 1, 0, 3s, 10s, true, p, true));

    // Our peers have moved on
    // Enough time has elapsed and we all agree, nothing left to dispute
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(10, 2, 1, 8, 3s, 10s, true, p, true));

    // If no peers, don't agree until time has passed.
    EXPECT_TRUE(ConsensusState::No == checkConsensus(0, 0, 0, 0, 3s, 10s, true, p, true));

    // Agree if no peers and enough time has passed.
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(0, 0, 0, 0, 3s, 16s, true, p, true));

    // We are done if there's nothing left to dispute, no matter how much
    // time has passed
    EXPECT_TRUE(ConsensusState::Yes == checkConsensus(10, 8, 1, 0, 1s, 19s, true, p, true));
}

TEST(ConsensusTest, standalone)
{
    using namespace std::chrono_literals;
    using namespace csf;
    SCOPED_TRACE("standalone");

    Sim s;
    PeerGroup const peers = s.createGroup(1);
    Peer* peer = peers[0];
    peer->targetLedgers = 1;
    peer->start();
    peer->submit(Tx{1});

    s.scheduler.step();

    // Inspect that the proper ledger was created
    auto const& lcl = peer->lastClosedLedger;
    EXPECT_TRUE(peer->prevLedgerID() == lcl.id());
    EXPECT_TRUE(lcl.seq() == Ledger::Seq{1});
    EXPECT_TRUE(lcl.txs().size() == 1);
    EXPECT_TRUE(lcl.txs().contains(Tx{1}));
    EXPECT_TRUE(peer->prevProposers == 0);
}

TEST(ConsensusTest, peers_agree)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("peers agree");

    ConsensusParms const parms{};
    Sim sim;
    PeerGroup peers = sim.createGroup(5);

    // Connected trust and network graphs with single fixed delay
    peers.trustAndConnect(peers, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

    // everyone submits their own ID as a TX
    for (Peer* p : peers)
        p->submit(Tx(static_cast<std::uint32_t>(p->id)));

    sim.run(1);

    // All peers are in sync
    EXPECT_TRUE(sim.synchronized());
    if (sim.synchronized())
    {
        for (Peer const* peer : peers)
        {
            auto const& lcl = peer->lastClosedLedger;
            EXPECT_TRUE(lcl.id() == peer->prevLedgerID());
            EXPECT_TRUE(lcl.seq() == Ledger::Seq{1});
            // All peers proposed
            EXPECT_TRUE(peer->prevProposers == peers.size() - 1);
            // All transactions were accepted
            for (std::uint32_t i = 0; i < peers.size(); ++i)
                EXPECT_TRUE(lcl.txs().contains(Tx{i}));
        }
    }
}

TEST(ConsensusTest, slow_peers)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("slow peers");

    // Several tests of a complete trust graph with a subset of peers
    // that have significantly longer network delays to the rest of the
    // network

    // Test when a slow peer doesn't delay a consensus quorum (4/5 agree)
    {
        ConsensusParms const parms{};
        Sim sim;
        PeerGroup slow = sim.createGroup(1);
        PeerGroup fast = sim.createGroup(4);
        PeerGroup network = fast + slow;

        // Fully connected trust graph
        network.trust(network);

        // Fast and slow network connections
        fast.connect(fast, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

        slow.connect(network, round<milliseconds>(1.1 * parms.ledgerGRANULARITY));

        // All peers submit their own ID as a transaction
        for (Peer* peer : network)
            peer->submit(Tx{static_cast<std::uint32_t>(peer->id)});

        sim.run(1);

        // Verify all peers have same LCL but are missing transaction 0
        // All peers are in sync even with a slower peer 0
        EXPECT_TRUE(sim.synchronized());
        if (sim.synchronized())
        {
            for (Peer const* peer : network)
            {
                auto const& lcl = peer->lastClosedLedger;
                EXPECT_TRUE(lcl.id() == peer->prevLedgerID());
                EXPECT_TRUE(lcl.seq() == Ledger::Seq{1});

                EXPECT_TRUE(peer->prevProposers == network.size() - 1);
                EXPECT_TRUE(peer->prevRoundTime == network[0]->prevRoundTime);

                EXPECT_TRUE(not lcl.txs().contains(Tx{0}));
                for (std::uint32_t i = 2; i < network.size(); ++i)
                    EXPECT_TRUE(lcl.txs().contains(Tx{i}));

                // Tx 0 didn't make it
                EXPECT_TRUE(peer->openTxs.contains(Tx{0}));
            }
        }
    }

    // Test when the slow peers delay a consensus quorum (4/6 agree)
    {
        // Run two tests
        //  1. The slow peers are participating in consensus
        //  2. The slow peers are just observing

        for (auto const isParticipant : {true, false})
        {
            ConsensusParms const parms{};

            Sim sim;
            PeerGroup slow = sim.createGroup(2);
            PeerGroup fast = sim.createGroup(4);
            PeerGroup network = fast + slow;

            // Connected trust graph
            network.trust(network);

            // Fast and slow network connections
            fast.connect(fast, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

            slow.connect(network, round<milliseconds>(1.1 * parms.ledgerGRANULARITY));

            for (Peer* peer : slow)
                peer->runAsValidator = isParticipant;

            // All peers submit their own ID as a transaction and relay it
            // to peers
            for (Peer* peer : network)
                peer->submit(Tx{static_cast<std::uint32_t>(peer->id)});

            sim.run(1);

            EXPECT_TRUE(sim.synchronized());
            if (sim.synchronized())
            {
                // Verify all peers have same LCL but are missing
                // transaction 0,1 which was not received by all peers
                // before the ledger closed
                for (Peer const* peer : network)
                {
                    // Closed ledger has all but transaction 0,1
                    auto const& lcl = peer->lastClosedLedger;
                    EXPECT_TRUE(lcl.seq() == Ledger::Seq{1});
                    EXPECT_TRUE(not lcl.txs().contains(Tx{0}));
                    EXPECT_TRUE(not lcl.txs().contains(Tx{1}));
                    for (std::uint32_t i = slow.size(); i < network.size(); ++i)
                        EXPECT_TRUE(lcl.txs().contains(Tx{i}));

                    // Tx 0-1 didn't make it
                    EXPECT_TRUE(peer->openTxs.contains(Tx{0}));
                    EXPECT_TRUE(peer->openTxs.contains(Tx{1}));
                }

                Peer const* slowPeer = slow[0];
                if (isParticipant)
                {
                    EXPECT_TRUE(slowPeer->prevProposers == network.size() - 1);
                }
                else
                {
                    EXPECT_TRUE(slowPeer->prevProposers == fast.size());
                }

                for (Peer const* peer : fast)
                {
                    // Due to the network link delay settings
                    //    Peer 0 initially proposes {0}
                    //    Peer 1 initially proposes {1}
                    //    Peers 2-5 initially propose {2,3,4,5}
                    // Since peers 2-5 agree, 4/6 > the initial 50% needed
                    // to include a disputed transaction, so Peer 0/1 switch
                    // to agree with those peers. Peer 0/1 then closes with
                    // an 80% quorum of agreeing positions (5/6) match.
                    //
                    // Peers 2-5 do not change position, since tx 0 or tx 1
                    // have less than the 50% initial threshold. They also
                    // cannot declare consensus, since 4/6 agreeing
                    // positions are < 80% threshold. They therefore need an
                    // additional timerEntry call to see the updated
                    // positions from Peer 0 & 1.

                    if (isParticipant)
                    {
                        EXPECT_TRUE(peer->prevProposers == network.size() - 1);
                        EXPECT_TRUE(peer->prevRoundTime > slowPeer->prevRoundTime);
                    }
                    else
                    {
                        EXPECT_TRUE(peer->prevProposers == fast.size() - 1);
                        // so all peers should have closed together
                        EXPECT_TRUE(peer->prevRoundTime == slowPeer->prevRoundTime);
                    }
                }
            }
        }
    }
}

TEST(ConsensusTest, close_time_disagree)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("close time disagree");

    // This is a very specialized test to get ledgers to disagree on
    // the close time. It unfortunately assumes knowledge about current
    // timing constants. This is a necessary evil to get coverage up
    // pending more extensive refactorings of timing constants.

    // In order to agree-to-disagree on the close time, there must be no
    // clear majority of nodes agreeing on a close time. This test
    // sets a relative offset to the peers internal clocks so that they
    // send proposals with differing times.

    // However, agreement is on the effective close time, not the
    // exact close time. The minimum closeTimeResolution is given by
    // ledgerPossibleTimeResolutions[0], which is currently 10s. This means
    // the skews need to be at least 10 seconds to have different effective
    // close times.

    // Complicating this matter is that nodes will ignore proposals
    // with times more than proposeFRESHNESS =20s in the past. So at
    // the minimum granularity, we have at most 3 types of skews
    // (0s,10s,20s).

    // This test therefore has 6 nodes, with 2 nodes having each type of
    // skew. Then no majority (1/3 < 1/2) of nodes will agree on an
    // actual close time.

    ConsensusParms const parms{};
    Sim sim;

    PeerGroup groupA = sim.createGroup(2);
    PeerGroup const groupB = sim.createGroup(2);
    PeerGroup const groupC = sim.createGroup(2);
    PeerGroup network = groupA + groupB + groupC;

    network.trust(network);
    network.connect(network, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

    // Run consensus without skew until we have a short close time
    // resolution
    Peer const* firstPeer = *groupA.begin();
    while (firstPeer->lastClosedLedger.closeTimeResolution() >= parms.proposeFRESHNESS)
        sim.run(1);

    // Introduce a shift on the time of 2/3 of peers
    for (Peer* peer : groupA)
        peer->clockSkew = parms.proposeFRESHNESS / 2;
    for (Peer* peer : groupB)
        peer->clockSkew = parms.proposeFRESHNESS;

    sim.run(1);

    // All nodes agreed to disagree on the close time
    EXPECT_TRUE(sim.synchronized());
    if (sim.synchronized())
    {
        for (Peer const* peer : network)
            EXPECT_TRUE(!peer->lastClosedLedger.closeAgree());
    }
}

TEST(ConsensusTest, wrong_lcl)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("wrong LCL");

    // Specialized test to exercise a temporary fork in which some peers
    // are working on an incorrect prior ledger.

    ConsensusParms const parms{};

    // Vary the time it takes to process validations to exercise detecting
    // the wrong LCL at different phases of consensus
    for (auto const validationDelay : {0ms, parms.ledgerMinClose})
    {
        // Consider 10 peers:
        // 0 1         2 3 4       5 6 7 8 9
        // minority   majorityA   majorityB
        //
        // Nodes 0-1 trust nodes 0-4
        // Nodes 2-9 trust nodes 2-9
        //
        // By submitting tx 0 to nodes 0-4 and tx 1 to nodes 5-9,
        // nodes 0-1 will generate the wrong LCL (with tx 0). The remaining
        // nodes will instead accept the ledger with tx 1.

        // Nodes 0-1 will detect this mismatch during a subsequent round
        // since nodes 2-4 will validate a different ledger.

        // Nodes 0-1 will acquire the proper ledger from the network and
        // resume consensus and eventually generate the dominant network
        // ledger.

        // This topology can potentially fork with the above trust relations
        // but that is intended for this test.

        Sim sim;

        PeerGroup minority = sim.createGroup(2);
        PeerGroup const majorityA = sim.createGroup(3);
        PeerGroup const majorityB = sim.createGroup(5);

        PeerGroup majority = majorityA + majorityB;
        PeerGroup const network = minority + majority;

        SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);
        minority.trustAndConnect(minority + majorityA, delay);
        majority.trustAndConnect(majority, delay);

        CollectByNode<JumpCollector> jumps;
        sim.collectors.add(jumps);

        EXPECT_TRUE(sim.trustGraph.canFork(parms.minConsensusPct / 100.));

        // initial round to set prior state
        sim.run(1);

        // Nodes in smaller UNL have seen tx 0, nodes in other unl have seen
        // tx 1
        for (Peer* peer : network)
            peer->delays.recvValidation = validationDelay;
        for (Peer* peer : (minority + majorityA))
            peer->openTxs.insert(Tx{0});
        for (Peer* peer : majorityB)
            peer->openTxs.insert(Tx{1});

        // Run for additional rounds
        // With no validation delay, only 2 more rounds are needed.
        //  1. Round to generate different ledgers
        //  2. Round to detect different prior ledgers (but still generate
        //    wrong ones) and recover within that round since wrong LCL
        //    is detected before we close
        //
        // With a validation delay of ledgerMinClose, we need 3 more
        // rounds.
        //  1. Round to generate different ledgers
        //  2. Round to detect different prior ledgers (but still generate
        //     wrong ones) but end up declaring consensus on wrong LCL (but
        //     with the right transaction set!). This is because we detect
        //     the wrong LCL after we have closed the ledger, so we declare
        //     consensus based solely on our peer proposals. But we haven't
        //     had time to acquire the right ledger.
        //  3. Round to correct
        sim.run(3);

        // The network never actually forks, since node 0-1 never see a
        // quorum of validations to fully validate the incorrect chain.

        // However, for a non zero-validation delay, the network is not
        // synchronized because nodes 0 and 1 are running one ledger behind
        EXPECT_TRUE(sim.branches() == 1);
        if (sim.branches() == 1)
        {
            for (Peer const* peer : majority)
            {
                // No jumps for majority nodes
                EXPECT_TRUE(jumps[peer->id].closeJumps.empty());
                EXPECT_TRUE(jumps[peer->id].fullyValidatedJumps.empty());
            }
            for (Peer const* peer : minority)
            {
                auto& peerJumps = jumps[peer->id];
                // last closed ledger jump between chains
                {
                    EXPECT_TRUE(peerJumps.closeJumps.size() == 1);
                    if (peerJumps.closeJumps.size() == 1)
                    {
                        JumpCollector::Jump const& jump = peerJumps.closeJumps.front();
                        // Jump is to a different chain
                        EXPECT_TRUE(jump.from.seq() <= jump.to.seq());
                        EXPECT_TRUE(!jump.to.isAncestor(jump.from));
                    }
                }
                // fully validated jump forward in same chain
                {
                    EXPECT_TRUE(peerJumps.fullyValidatedJumps.size() == 1);
                    if (peerJumps.fullyValidatedJumps.size() == 1)
                    {
                        JumpCollector::Jump const& jump = peerJumps.fullyValidatedJumps.front();
                        // Jump is to a different chain with same seq
                        EXPECT_TRUE(jump.from.seq() < jump.to.seq());
                        EXPECT_TRUE(jump.to.isAncestor(jump.from));
                    }
                }
            }
        }
    }

    {
        // Additional test engineered to switch LCL during the establish
        // phase. This was added to trigger a scenario that previously
        // crashed, in which switchLCL switched from establish to open
        // phase, but still processed the establish phase logic.

        // Loner node will accept an initial ledger A, but all other nodes
        // accept ledger B a bit later. By delaying the time it takes
        // to process a validation, loner node will detect the wrongLCL
        // after it is already in the establish phase of the next round.

        Sim sim;
        PeerGroup loner = sim.createGroup(1);
        PeerGroup const friends = sim.createGroup(3);
        loner.trust(loner + friends);

        PeerGroup const others = sim.createGroup(6);
        PeerGroup clique = friends + others;
        clique.trust(clique);

        PeerGroup network = loner + clique;
        network.connect(network, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

        // initial round to set prior state
        sim.run(1);
        for (Peer* peer : (loner + friends))
            peer->openTxs.insert(Tx(0));
        for (Peer* peer : others)
            peer->openTxs.insert(Tx(1));

        // Delay validation processing
        for (Peer* peer : network)
            peer->delays.recvValidation = parms.ledgerGRANULARITY;

        // additional rounds to generate wrongLCL and recover
        sim.run(2);

        // Check all peers recovered
        for (Peer const* p : network)
            EXPECT_TRUE(p->prevLedgerID() == network[0]->prevLedgerID());
    }
}

TEST(ConsensusTest, consensus_close_time_rounding)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("consensus close time rounding");

    // This is a specialized test engineered to yield ledgers with different
    // close times even though the peers believe they had close time
    // consensus on the ledger.
    ConsensusParms const parms;

    Sim sim;

    // This requires a group of 4 fast and 2 slow peers to create a
    // situation in which a subset of peers requires seeing additional
    // proposals to declare consensus.
    PeerGroup slow = sim.createGroup(2);
    PeerGroup fast = sim.createGroup(4);
    PeerGroup network = fast + slow;

    // Connected trust graph
    network.trust(network);

    // Fast and slow network connections
    fast.connect(fast, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));
    slow.connect(network, round<milliseconds>(1.1 * parms.ledgerGRANULARITY));

    // Run to the ledger *prior* to decreasing the resolution
    sim.run(kIncreaseLedgerTimeResolutionEvery - 2);

    // In order to create the discrepancy, we want a case where if
    //   X = effCloseTime(closeTime, resolution, parentCloseTime)
    //   X != effCloseTime(X, resolution, parentCloseTime)
    //
    // That is, the effective close time is not a fixed point. This can
    // happen if X = parentCloseTime + 1, but a subsequent rounding goes
    // to the next highest multiple of resolution.

    // So we want to find an offset  (now + offset) % 30s = 15
    //                               (now + offset) % 20s = 15
    // This way, the next ledger will close and round up   Due to the
    // network delay settings, the round of consensus will take 5s, so
    // the next ledger's close time will

    NetClock::Duration when = network[0]->now().time_since_epoch();

    // Check we are before the 30s to 20s transition
    NetClock::Duration const resolution = network[0]->lastClosedLedger.closeTimeResolution();
    EXPECT_TRUE(resolution == NetClock::Duration{30s});

    while (((when % NetClock::Duration{30s}) != NetClock::Duration{15s}) ||
           ((when % NetClock::Duration{20s}) != NetClock::Duration{15s}))
        when += 1s;
    // Advance the clock without consensus running (IS THIS WHAT
    // PREVENTS IT IN PRACTICE?)
    sim.scheduler.stepFor(NetClock::TimePoint{when} - network[0]->now());

    // Run one more ledger with 30s resolution
    sim.run(1);
    EXPECT_TRUE(sim.synchronized());
    if (sim.synchronized())
    {
        // close time should be ahead of clock time since we engineered
        // the close time to round up
        for (Peer const* peer : network)
        {
            EXPECT_TRUE(peer->lastClosedLedger.closeTime() > peer->now());
            EXPECT_TRUE(peer->lastClosedLedger.closeAgree());
        }
    }

    // All peers submit their own ID as a transaction
    for (Peer* peer : network)
        peer->submit(Tx{static_cast<std::uint32_t>(peer->id)});

    // Run 1 more round, this time it will have a decreased
    // resolution of 20 seconds.

    // The network delays are engineered so that the slow peers
    // initially have the wrong tx hash, but they see a majority
    // of agreement from their peers and declare consensus
    //
    // The trick is that everyone starts with a raw close time of
    //  84681s
    // Which has
    //   effCloseTime(86481s, 20s,  86490s) = 86491s
    // However, when the slow peers update their position, they change
    // the close time to 86451s. The fast peers declare consensus with
    // the 86481s as their position still.
    //
    // When accepted the ledger
    // - fast peers use eff(86481s) -> 86491s as the close time
    // - slow peers use eff(eff(86481s)) -> eff(86491s) -> 86500s!

    sim.run(1);

    EXPECT_TRUE(sim.synchronized());
}

TEST(ConsensusTest, fork)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("fork");

    std::uint32_t const numPeers = 10;
    // Vary overlap between two UNLs
    for (std::uint32_t overlap = 0; overlap <= numPeers; ++overlap)
    {
        ConsensusParms const parms{};
        Sim sim;

        std::uint32_t const numA = (numPeers - overlap) / 2;
        std::uint32_t const numB = numPeers - numA - overlap;

        PeerGroup const aOnly = sim.createGroup(numA);
        PeerGroup const bOnly = sim.createGroup(numB);
        PeerGroup const commonOnly = sim.createGroup(overlap);

        PeerGroup a = aOnly + commonOnly;
        PeerGroup b = bOnly + commonOnly;

        PeerGroup const network = a + b;

        SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);
        a.trustAndConnect(a, delay);
        b.trustAndConnect(b, delay);

        // Initial round to set prior state
        sim.run(1);
        for (Peer* peer : network)
        {
            // Nodes have only seen transactions from their neighbors
            peer->openTxs.insert(Tx{static_cast<std::uint32_t>(peer->id)});
            for (Peer const* to : sim.trustGraph.trustedPeers(peer))
                peer->openTxs.insert(Tx{static_cast<std::uint32_t>(to->id)});
        }
        sim.run(1);

        // Fork should not happen for 40% or greater overlap
        // Since the overlapped nodes have a UNL that is the union of the
        // two cliques, the maximum sized UNL list is the number of peers
        if (overlap > 0.4 * numPeers)
        {
            EXPECT_TRUE(sim.synchronized());
        }
        else
        {
            // Even if we do fork, there shouldn't be more than 3 ledgers
            // One for cliqueA, one for cliqueB and one for nodes in both
            EXPECT_TRUE(sim.branches() <= 3);
        }
    }
}

TEST(ConsensusTest, failed_round_log)
{
    using namespace csf;
    using namespace std::chrono;

    // The fork test's setup with one peer in both UNLs: that peer cannot
    // reach consensus with either clique.
    ConsensusParms const parms{};
    Sim sim;
    sim.sink.threshold(beast::Severity::Error);

    PeerGroup const common = sim.createGroup(1);
    PeerGroup a = sim.createGroup(4) + common;
    PeerGroup b = sim.createGroup(5) + common;
    SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);
    a.trustAndConnect(a, delay);
    b.trustAndConnect(b, delay);

    std::stringstream out;
    {
        auto* const oldBuf = std::cout.rdbuf(out.rdbuf());
        ScopeExit const restoreCout{[oldBuf] noexcept { std::cout.rdbuf(oldBuf); }};
        sim.run(1);
        for (Peer* peer : a + b)
        {
            peer->openTxs.insert(Tx{static_cast<std::uint32_t>(peer->id)});
            for (Peer const* to : sim.trustGraph.trustedPeers(peer))
                peer->openTxs.insert(Tx{static_cast<std::uint32_t>(to->id)});
        }
        sim.run(1);
    }

    // Keyed by "Peer N: ... ledger S": the rounds with a reason line, and how
    // many full-state summaries each round logged.
    std::set<std::string> failedRounds;
    std::map<std::string, int> summaries;
    std::size_t details = 0;
    auto const roundKey = [](std::string const& line, std::size_t seqPos) {
        auto const peerPos = line.find("Peer ");
        auto const seqEnd = line.find_first_not_of("0123456789", seqPos);
        return line.substr(peerPos, line.find(':', peerPos) - peerPos) + " ledger " +
            line.substr(seqPos, seqEnd - seqPos);
    };
    std::string line;
    while (std::getline(out, line))
    {
        EXPECT_LT(line.size(), 12 * 1024u);
        static std::string const kState = "Consensus state for ledger ";
        if (auto const pos = line.find(kState); pos != std::string::npos)
        {
            if (!line.contains(" summary "))
            {
                ++details;
                continue;
            }
            ++summaries[roundKey(line, pos + kState.size())];
            // The summary leaves out the per-entry collections.
            EXPECT_EQ(line.find("\"disputes\""), std::string::npos);
            EXPECT_EQ(line.find("\"peer_positions\""), std::string::npos);
            continue;
        }
        for (std::string const reason :
             {"Consensus expired for ledger ", "Unable to reach consensus for ledger "})
        {
            if (auto const pos = line.find(reason); pos != std::string::npos)
                failedRounds.insert(roundKey(line, pos + reason.size()));
        }
    }

    EXPECT_FALSE(failedRounds.empty());
    EXPECT_GT(details, 0u);
    // Each failed round logs its full state once.
    for (auto const& key : failedRounds)
        EXPECT_EQ(summaries[key], 1) << key;
    EXPECT_EQ(summaries.size(), failedRounds.size());
}

TEST(ConsensusTest, hub_network)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("hub network");

    // Simulate a set of 5 validators that aren't directly connected but
    // rely on a single hub node for communication

    ConsensusParms const parms{};
    Sim sim;
    PeerGroup validators = sim.createGroup(5);
    PeerGroup center = sim.createGroup(1);
    validators.trust(validators);
    center.trust(validators);

    SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);
    validators.connect(center, delay);

    center[0]->runAsValidator = false;

    // prep round to set initial state.
    sim.run(1);

    // everyone submits their own ID as a TX and relay it to peers
    for (Peer* p : validators)
        p->submit(Tx(static_cast<std::uint32_t>(p->id)));

    sim.run(1);

    // All peers are in sync
    EXPECT_TRUE(sim.synchronized());
}

TEST(ConsensusTest, preferred_by_branch)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("preferred by branch");

    // Simulate network splits that are prevented from forking when using
    // preferred ledger by trie.  This is a contrived example that involves
    // excessive network splits, but demonstrates the safety improvement
    // from the preferred ledger by trie approach.

    // Consider 10 validating nodes that comprise a single common UNL
    // Ledger history:
    // 1:           A
    //            _/ \_
    // 2:         B    C
    //          _/  _/  \_
    // 3:       D   C'  |||||||| (8 different ledgers)

    // - All nodes generate the common ledger A
    // - 2 nodes generate B and 8 nodes generate C
    // - Only 1 of the C nodes sees all the C validations and fully
    //   validates C. The rest of the C nodes split at just the right time
    //   such that they never see any C validations but their own.
    // - The C nodes continue and generate 8 different child ledgers.
    // - Meanwhile, the D nodes only saw 1 validation for C and 2
    // validations
    //   for B.
    // - The network reconnects and the validations for generation 3 ledgers
    //   are observed (D and the 8 C's)
    // - In the old approach, 2 votes for D outweighs 1 vote for each C'
    //   so the network would avalanche towards D and fully validate it
    //   EVEN though C was fully validated by one node
    // - In the new approach, 2 votes for D are not enough to outweigh the
    //   8 implicit votes for C, so nodes will avalanche to C instead

    ConsensusParms const parms{};
    Sim sim;

    // Goes A->B->D
    PeerGroup const groupABD = sim.createGroup(2);
    // Single node that initially fully validates C before the split
    PeerGroup groupCfast = sim.createGroup(1);
    // Generates C, but fails to fully validate before the split
    PeerGroup groupCsplit = sim.createGroup(7);

    PeerGroup groupNotFastC = groupABD + groupCsplit;
    PeerGroup network = groupABD + groupCsplit + groupCfast;

    SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);
    SimDuration const fDelay = round<milliseconds>(0.1 * parms.ledgerGRANULARITY);

    network.trust(network);
    // C must have a shorter delay to see all the validations before the
    // other nodes
    network.connect(groupCfast, fDelay);
    // The rest of the network is connected at the same speed
    groupNotFastC.connect(groupNotFastC, delay);

    Disruptor dc(network, groupCfast, groupCsplit, delay);
    sim.collectors.add(dc);

    // Consensus round to generate ledger A
    sim.run(1);
    EXPECT_TRUE(sim.synchronized());

    // Next round generates B and C
    // To force B, we inject an extra transaction in to those nodes
    for (Peer* peer : groupABD)
    {
        peer->txInjections.emplace(peer->lastClosedLedger.seq(), Tx{42});
    }
    // The Disruptor will ensure that nodes disconnect before the C
    // validations make it to all but the fastC node
    sim.run(1);

    // We are no longer in sync, but have not yet forked:
    // 9 nodes consider A the last fully validated ledger and fastC sees C
    EXPECT_TRUE(!sim.synchronized());
    EXPECT_TRUE(sim.branches() == 1);

    //  Run another round to generate the 8 different C' ledgers
    for (Peer* p : network)
        p->submit(Tx(static_cast<std::uint32_t>(p->id)));
    sim.run(1);

    // Still not forked
    EXPECT_TRUE(!sim.synchronized());
    EXPECT_TRUE(sim.branches() == 1);

    // Disruptor will reconnect all but the fastC node
    sim.run(1);

    EXPECT_TRUE(sim.branches() == 1);
    if (sim.branches() == 1)
    {
        EXPECT_TRUE(sim.synchronized());
    }
    else  // old approach caused a fork
    {
        EXPECT_TRUE(sim.branches(groupNotFastC) == 1);
        EXPECT_TRUE(sim.synchronized(groupNotFastC) == 1);
    }
}

TEST(ConsensusTest, pause_for_laggards)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("pause for laggards");

    // Test that validators that jump ahead of the network slow
    // down.

    // We engineer the following validated ledger history scenario:
    //
    //  / --> B1 --> C1 --> ... -> G1  "ahead"
    // A
    //  \ --> B2 --> C2 "behind"
    //
    // After validating a common ledger A, a set of "behind" validators
    // briefly run slower and validate the lower chain of ledgers.
    // The "ahead" validators run normal speed and run ahead validating the
    // upper chain of ledgers.
    //
    // Due to the uncommitted support definition of the preferred branch
    // protocol, even if the "behind" validators are a majority, the "ahead"
    // validators cannot jump to the proper branch until the "behind"
    // validators catch up to the same sequence number. For this test to
    // succeed, the ahead validators need to briefly slow down consensus.

    ConsensusParms const parms{};
    Sim sim;
    SimDuration const delay = round<milliseconds>(0.2 * parms.ledgerGRANULARITY);

    PeerGroup behind = sim.createGroup(3);
    PeerGroup const ahead = sim.createGroup(2);
    PeerGroup network = ahead + behind;

    HashSet<Peer::NodeKeyT> trustedKeys;
    for (Peer const* p : network)
        trustedKeys.insert(p->key);
    for (Peer* p : network)
        p->trustedKeys = trustedKeys;

    network.trustAndConnect(network, delay);

    // Initial seed round to set prior state
    sim.run(1);

    // Have the "behind" group initially take a really long time to
    // accept a ledger after ending deliberation
    for (Peer* p : behind)
        p->delays.ledgerAccept = 20s;

    // Use the collector to revert the delay after the single
    // slow ledger is generated
    UndoDelay undoDelay{behind};
    sim.collectors.add(undoDelay);

    // Run the simulation for 100 seconds of simulation time with
    std::chrono::nanoseconds const simDuration = 100s;

    // Simulate clients submitting 1 tx every 5 seconds to a random
    // validator
    Rate const rate{.count = 1, .duration = 5s};
    auto peerSelector = makeSelector(
        network.begin(), network.end(), std::vector<double>(network.size(), 1.), sim.rng);
    auto const txSubmitter = makeSubmitter(
        ConstantDistribution{rate.inv()},
        sim.scheduler.now(),
        sim.scheduler.now() + simDuration,
        peerSelector,
        sim.scheduler,
        sim.rng);

    // Run simulation
    sim.run(simDuration);

    // Verify that the network recovered
    EXPECT_TRUE(sim.synchronized());
}

TEST(ConsensusTest, disputes)
{
    SCOPED_TRACE("disputes");

    using namespace csf;

    // Test dispute objects directly
    using Dispute = CsfDisputedTx;

    Tx const txTrue{99};
    Tx const txFalse{98};
    Tx const txFollowingTrue{97};
    Tx const txFollowingFalse{96};
    int const numPeers = 100;
    ConsensusParms const p;
    std::size_t peersUnchanged = 0;

    auto clog = std::make_unique<std::stringstream>();

    // Three cases:
    // 1 proposing, initial vote yes
    // 2 proposing, initial vote no
    // 3 not proposing, initial vote doesn't matter after the first update,
    // use yes
    {
        Dispute proposingTrue = makeDisputedTx(txTrue, true, numPeers);
        Dispute proposingFalse = makeDisputedTx(txFalse, false, numPeers);
        Dispute followingTrue = makeDisputedTx(txFollowingTrue, true, numPeers);
        Dispute followingFalse = makeDisputedTx(txFollowingFalse, false, numPeers);
        EXPECT_TRUE(proposingTrue.id() == 99);
        EXPECT_TRUE(proposingFalse.id() == 98);
        EXPECT_TRUE(followingTrue.id() == 97);
        EXPECT_TRUE(followingFalse.id() == 96);

        // Create an even split in the peer votes
        for (int i = 0; i < numPeers; ++i)
        {
            EXPECT_TRUE(proposingTrue.setVote(PeerID(i), i < 50));
            EXPECT_TRUE(proposingFalse.setVote(PeerID(i), i < 50));
            EXPECT_TRUE(followingTrue.setVote(PeerID(i), i < 50));
            EXPECT_TRUE(followingFalse.setVote(PeerID(i), i < 50));
        }
        // Switch the middle vote to match mine
        EXPECT_TRUE(proposingTrue.setVote(PeerID(50), true));
        EXPECT_TRUE(proposingFalse.setVote(PeerID(49), false));
        EXPECT_TRUE(followingTrue.setVote(PeerID(50), true));
        EXPECT_TRUE(followingFalse.setVote(PeerID(49), false));

        // no changes yet
        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);
        EXPECT_TRUE(!isStalled(proposingTrue, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(proposingFalse, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingTrue, p, false, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingFalse, p, false, peersUnchanged, clog));
        EXPECT_TRUE(clog->str().empty());

        // I'm in the majority, my vote should not change
        EXPECT_TRUE(!proposingTrue.updateVote(5, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(5, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(5, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(5, false, p));

        EXPECT_TRUE(!proposingTrue.updateVote(10, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(10, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(10, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(10, false, p));

        peersUnchanged = 2;
        EXPECT_TRUE(!isStalled(proposingTrue, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(proposingFalse, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingTrue, p, false, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingFalse, p, false, peersUnchanged, clog));
        EXPECT_TRUE(clog->str().empty());

        // Right now, the vote is 51%. The requirement is about to jump to
        // 65%
        EXPECT_TRUE(proposingTrue.updateVote(55, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(55, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(55, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(55, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == false);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);
        // 16 validators change their vote to match my original vote
        for (int i = 0; i < 16; ++i)
        {
            auto const pTrue = PeerID(numPeers - i - 1);
            auto const pFalse = PeerID(i);
            EXPECT_TRUE(proposingTrue.setVote(pTrue, true));
            EXPECT_TRUE(proposingFalse.setVote(pFalse, false));
            EXPECT_TRUE(followingTrue.setVote(pTrue, true));
            EXPECT_TRUE(followingFalse.setVote(pFalse, false));
        }
        // The vote should now be 66%, threshold is 65%
        EXPECT_TRUE(proposingTrue.updateVote(60, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(60, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(60, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(60, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        // Threshold jumps to 70%
        EXPECT_TRUE(proposingTrue.updateVote(86, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(86, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(86, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(86, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == false);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        // 5 more validators change their vote to match my original vote
        for (int i = 16; i < 21; ++i)
        {
            auto const pTrue = PeerID(numPeers - i - 1);
            auto const pFalse = PeerID(i);
            EXPECT_TRUE(proposingTrue.setVote(pTrue, true));
            EXPECT_TRUE(proposingFalse.setVote(pFalse, false));
            EXPECT_TRUE(followingTrue.setVote(pTrue, true));
            EXPECT_TRUE(followingFalse.setVote(pFalse, false));
        }

        // The vote should now be 71%, threshold is 70%
        EXPECT_TRUE(proposingTrue.updateVote(90, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(90, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(90, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(90, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        // The vote should now be 71%, threshold is 70%
        EXPECT_TRUE(!proposingTrue.updateVote(150, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(150, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(150, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(150, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        // The vote should now be 71%, threshold is 70%
        EXPECT_TRUE(!proposingTrue.updateVote(190, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(190, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(190, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(190, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        peersUnchanged = 3;
        EXPECT_TRUE(!isStalled(proposingTrue, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(proposingFalse, p, true, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingTrue, p, false, peersUnchanged, clog));
        EXPECT_TRUE(!isStalled(followingFalse, p, false, peersUnchanged, clog));
        EXPECT_TRUE(clog->str().empty());

        // Threshold jumps to 95%
        EXPECT_TRUE(proposingTrue.updateVote(220, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(220, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(220, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(220, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == false);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        // 25 more validators change their vote to match my original vote
        for (int i = 21; i < 46; ++i)
        {
            auto const pTrue = PeerID(numPeers - i - 1);
            auto const pFalse = PeerID(i);
            EXPECT_TRUE(proposingTrue.setVote(pTrue, true));
            EXPECT_TRUE(proposingFalse.setVote(pFalse, false));
            EXPECT_TRUE(followingTrue.setVote(pTrue, true));
            EXPECT_TRUE(followingFalse.setVote(pFalse, false));
        }

        // The vote should now be 96%, threshold is 95%
        EXPECT_TRUE(proposingTrue.updateVote(250, true, p));
        EXPECT_TRUE(!proposingFalse.updateVote(250, true, p));
        EXPECT_TRUE(!followingTrue.updateVote(250, false, p));
        EXPECT_TRUE(!followingFalse.updateVote(250, false, p));

        EXPECT_TRUE(proposingTrue.getOurVote() == true);
        EXPECT_TRUE(proposingFalse.getOurVote() == false);
        EXPECT_TRUE(followingTrue.getOurVote() == true);
        EXPECT_TRUE(followingFalse.getOurVote() == false);

        for (peersUnchanged = 0; peersUnchanged < 6; ++peersUnchanged)
        {
            EXPECT_TRUE(!isStalled(proposingTrue, p, true, peersUnchanged, clog));
            EXPECT_TRUE(!isStalled(proposingFalse, p, true, peersUnchanged, clog));
            EXPECT_TRUE(!isStalled(followingTrue, p, false, peersUnchanged, clog));
            EXPECT_TRUE(!isStalled(followingFalse, p, false, peersUnchanged, clog));
            EXPECT_TRUE(clog->str().empty());
        }

        auto const expectStalled = [&clog](
                                       int txid,
                                       bool ourVote,
                                       int ourTime,
                                       int peerTime,
                                       int support,
                                       std::uint32_t line) {
            using namespace std::string_literals;

            auto const s = clog->str();
            SCOPED_TRACE(::testing::Message() << __FILE__ << ":" << line);
            EXPECT_NE(s.find("stalled"), s.npos) << s;
            EXPECT_TRUE(s.starts_with("Transaction "s + std::to_string(txid))) << s;
            EXPECT_NE(s.find("voting "s + (ourVote ? "YES" : "NO")), s.npos) << s;
            EXPECT_NE(s.find("for "s + std::to_string(ourTime) + " rounds."s), s.npos) << s;
            EXPECT_NE(s.find("votes in "s + std::to_string(peerTime) + " rounds."), s.npos) << s;
            EXPECT_TRUE(s.ends_with("has "s + std::to_string(support) + "% support. "s)) << s;
            clog = std::make_unique<std::stringstream>();
        };

        for (int i = 0; i < 1; ++i)
        {
            EXPECT_TRUE(!proposingTrue.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!proposingFalse.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!followingTrue.updateVote(250 + (10 * i), false, p));
            EXPECT_TRUE(!followingFalse.updateVote(250 + (10 * i), false, p));

            EXPECT_TRUE(proposingTrue.getOurVote() == true);
            EXPECT_TRUE(proposingFalse.getOurVote() == false);
            EXPECT_TRUE(followingTrue.getOurVote() == true);
            EXPECT_TRUE(followingFalse.getOurVote() == false);

            // true vote has changed recently, so not stalled
            EXPECT_TRUE(!isStalled(proposingTrue, p, true, 0, clog));
            EXPECT_TRUE(clog->str().empty());
            // remaining votes have been unchanged in so long that we only
            // need to hit the second round at 95% to be stalled, regardless
            // of peers
            EXPECT_TRUE(isStalled(proposingFalse, p, true, 0, clog));
            expectStalled(98, false, 11, 0, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, 0, clog));
            expectStalled(97, true, 11, 0, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, 0, clog));
            expectStalled(96, false, 11, 0, 3, __LINE__);

            // true vote has changed recently, so not stalled
            EXPECT_TRUE(!isStalled(proposingTrue, p, true, peersUnchanged, clog));
            EXPECT_TRUE(clog->str().empty()) << clog->str();
            // remaining votes have been unchanged in so long that we only
            // need to hit the second round at 95% to be stalled, regardless
            // of peers
            EXPECT_TRUE(isStalled(proposingFalse, p, true, peersUnchanged, clog));
            expectStalled(98, false, 11, 6, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, peersUnchanged, clog));
            expectStalled(97, true, 11, 6, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, peersUnchanged, clog));
            expectStalled(96, false, 11, 6, 3, __LINE__);
        }
        for (int i = 1; i < 3; ++i)
        {
            EXPECT_TRUE(!proposingTrue.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!proposingFalse.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!followingTrue.updateVote(250 + (10 * i), false, p));
            EXPECT_TRUE(!followingFalse.updateVote(250 + (10 * i), false, p));

            EXPECT_TRUE(proposingTrue.getOurVote() == true);
            EXPECT_TRUE(proposingFalse.getOurVote() == false);
            EXPECT_TRUE(followingTrue.getOurVote() == true);
            EXPECT_TRUE(followingFalse.getOurVote() == false);

            // true vote changed 2 rounds ago, and peers are changing, so
            // not stalled
            EXPECT_TRUE(!isStalled(proposingTrue, p, true, 0, clog));
            EXPECT_TRUE(clog->str().empty()) << clog->str();
            // still stalled
            EXPECT_TRUE(isStalled(proposingFalse, p, true, 0, clog));
            expectStalled(98, false, 11 + i, 0, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, 0, clog));
            expectStalled(97, true, 11 + i, 0, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, 0, clog));
            expectStalled(96, false, 11 + i, 0, 3, __LINE__);

            // true vote changed 2 rounds ago, and peers are NOT changing,
            // so stalled
            EXPECT_TRUE(isStalled(proposingTrue, p, true, peersUnchanged, clog));
            expectStalled(99, true, 1 + i, 6, 97, __LINE__);
            // still stalled
            EXPECT_TRUE(isStalled(proposingFalse, p, true, peersUnchanged, clog));
            expectStalled(98, false, 11 + i, 6, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, peersUnchanged, clog));
            expectStalled(97, true, 11 + i, 6, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, peersUnchanged, clog));
            expectStalled(96, false, 11 + i, 6, 3, __LINE__);
        }
        for (int i = 3; i < 5; ++i)
        {
            EXPECT_TRUE(!proposingTrue.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!proposingFalse.updateVote(250 + (10 * i), true, p));
            EXPECT_TRUE(!followingTrue.updateVote(250 + (10 * i), false, p));
            EXPECT_TRUE(!followingFalse.updateVote(250 + (10 * i), false, p));

            EXPECT_TRUE(proposingTrue.getOurVote() == true);
            EXPECT_TRUE(proposingFalse.getOurVote() == false);
            EXPECT_TRUE(followingTrue.getOurVote() == true);
            EXPECT_TRUE(followingFalse.getOurVote() == false);

            EXPECT_TRUE(isStalled(proposingTrue, p, true, 0, clog));
            expectStalled(99, true, 1 + i, 0, 97, __LINE__);
            EXPECT_TRUE(isStalled(proposingFalse, p, true, 0, clog));
            expectStalled(98, false, 11 + i, 0, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, 0, clog));
            expectStalled(97, true, 11 + i, 0, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, 0, clog));
            expectStalled(96, false, 11 + i, 0, 3, __LINE__);

            EXPECT_TRUE(isStalled(proposingTrue, p, true, peersUnchanged, clog));
            expectStalled(99, true, 1 + i, 6, 97, __LINE__);
            EXPECT_TRUE(isStalled(proposingFalse, p, true, peersUnchanged, clog));
            expectStalled(98, false, 11 + i, 6, 2, __LINE__);
            EXPECT_TRUE(isStalled(followingTrue, p, false, peersUnchanged, clog));
            expectStalled(97, true, 11 + i, 6, 97, __LINE__);
            EXPECT_TRUE(isStalled(followingFalse, p, false, peersUnchanged, clog));
            expectStalled(96, false, 11 + i, 6, 3, __LINE__);
        }
    }
}

TEST(ConsensusTest, median_close_offset)
{
    using namespace std::chrono;
    using namespace std::chrono_literals;
    SCOPED_TRACE("median close offset");

    // 815_000_000 seconds past the XRPL epoch (2000-01-01) lands in late 2025.
    constexpr NetClock::Rep baseSec = 815'000'000;
    auto const tp = [&](std::int64_t deltaSec) {
        auto const v = static_cast<std::int64_t>(baseSec) + deltaSec;
        return NetClock::TimePoint{NetClock::Duration{static_cast<NetClock::Rep>(v)}};
    };
    auto const base = tp(0);

    auto const make = [](NetClock::TimePoint self,
                         std::initializer_list<std::pair<NetClock::TimePoint, int>> peers) {
        ConsensusCloseTimes c;
        c.self = self;
        for (auto const& [t, w] : peers)
            c.peers[t] += w;
        return c;
    };

    auto const minusSec = tp(-1);
    auto const plusSec = tp(1);
    auto const plusTwoSec = tp(2);
    auto const plusHour = tp(3600);
    auto const minusHour = tp(-3600);

    // Empty peers map: self alone -> 0s.
    EXPECT_EQ(medianCloseOffset(make(base, {})), 0s);

    // Negative offset round-trips correctly through unsigned NetClock::Duration.
    EXPECT_EQ(medianCloseOffset(make(plusHour, {{base, 5}})), -1h);

    // Smallest non-trivial sample: self + 1 peer (total=2, halfway=1).
    // With no honest majority the lower-median tie-break is asymmetric, so
    // a lone outlier peer determines the result. A HIGH peer loses (self is
    // the earlier, lower-median bin) and a LOW peer wins. This is a limitation
    // without an honest majority: doAccept passes the -1h offset to
    // TimeKeeper::adjustCloseTime, which moves the local clock toward it.
    EXPECT_EQ(medianCloseOffset(make(base, {{plusHour, 1}})), 0s);
    EXPECT_EQ(medianCloseOffset(make(base, {{minusHour, 1}})), -1h);

    // 4 honest spread: {-1s:1, base:2, +1s:1}.
    // total=5, halfway=3, -1s=1, base(self+peers+tally)=4 >= 3, median=base.
    EXPECT_EQ(medianCloseOffset(make(base, {{minusSec, 1}, {base, 2}, {plusSec, 1}})), 0s);

    // 3 honest spread + 1 byz outlier at +1h (under threshold).
    // total=5, halfway=3, -1s=1, base(self+peers+tally)=3 >= 3, median=base.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 1}, {base, 1}, {plusSec, 1}, {plusHour, 1}})), 0s);

    // 2 honest spread + 2 colluded byz HIGH at +1h (under threshold).
    // total=5, halfway=3, -1s=1, base(self+peers+tally)=3 >= 3, median=base.
    EXPECT_EQ(medianCloseOffset(make(base, {{minusSec, 1}, {base, 1}, {plusHour, 2}})), 0s);

    // 1 honest + 3 colluded byz HIGH at +1h (past threshold).
    // total=5, halfway=3, base(self+peers+tally)=2, +1h=5 >= 3, median=+1h.
    EXPECT_EQ(medianCloseOffset(make(base, {{base, 1}, {plusHour, 3}})), 1h);

    // 3 colluded byz LOW at -1h (mirror).
    // total=5, halfway=3, -1h=3 >= 3, median=-1h.
    EXPECT_EQ(medianCloseOffset(make(base, {{minusHour, 3}, {base, 1}})), -1h);

    // 35 honest spread: {-1s:5, base:21, +1s:8, +2s:2}.
    // total=36, halfway=18, -1s=5, base(self+peers+tally)=26 >= 18, median=base.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 5}, {base, 20}, {plusSec, 8}, {plusTwoSec, 2}})),
        0s);

    // 17 colluded byz HIGH at +1h (47%, under threshold). Honest 18 = {-1s:4, base:13, +1s:1}.
    // total=36, halfway=18, -1s=4, base(self+peers+tally)=18 >= 18, median=base.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 4}, {base, 13}, {plusSec, 1}, {plusHour, 17}})),
        0s);

    // 17 colluded byz LOW at -1h. Same honest distribution.
    // total=36, halfway=18, -1h=17, -1s=21 >= 18, median=-1s.
    // Byz under threshold but still shifts median to lowest honest second —
    // bounded by the honest spread.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusHour, 17}, {minusSec, 4}, {base, 13}, {plusSec, 1}})),
        -1s);

    // 18 colluded byz HIGH at +1h (exact half). Honest 17 = {-1s:3, base:13, +1s:1}.
    // total=36, halfway=18, -1s=3, base(self+peers+tally)=17, +1s=18 >= 18, median=+1s.
    // Honest+self can't reach halfway at base, so median lands at first honest bin above.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 3}, {base, 13}, {plusSec, 1}, {plusHour, 18}})),
        1s);

    // 18 byz LOW at -1h (exact half, lower-median tie favors byz).
    // total=36, halfway=18, -1h=18 >= 18, median=-1h.
    // Documents a limitation: at exactly N/2 Byzantine, LOW-side coalition wins the
    // median outright. Honest majority (>= N/2+1) avoids this.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusHour, 18}, {minusSec, 3}, {base, 13}, {plusSec, 1}})),
        -1h);

    // 19 byz HIGH at +1h (past threshold). Honest 16 = {-1s:3, base:12, +1s:1}.
    // total=36, halfway=18, -1s=3, base(self+peers+tally)=16, +1s=17, +1h=36 >= 18, median=+1h.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 3}, {base, 12}, {plusSec, 1}, {plusHour, 19}})),
        1h);

    // 19 byz LOW at -1h (past threshold, mirror).
    // total=36, halfway=18, -1h=19 >= 18, median=-1h.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusHour, 19}, {minusSec, 3}, {base, 12}, {plusSec, 1}})),
        -1h);

    // 99 honest spread: {-1s:15, base:60, +1s:20, +2s:4} = 99.
    // total=100, halfway=50, -1s=15, base(self+peers+tally)=76 >= 50, median=base.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 15}, {base, 60}, {plusSec, 20}, {plusTwoSec, 4}})),
        0s);

    // 49 byz HIGH at +1h (under threshold). Honest 50 = {-1s:5, base:44, +1s:1}.
    // total=100, halfway=50, -1s=5, base(self+peers+tally)=50 >= 50, median=base.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 5}, {base, 44}, {plusSec, 1}, {plusHour, 49}})),
        0s);

    // 50 byz HIGH at +1h (exact half). Honest 49 = {-1s:5, base:43, +1s:1}.
    // total=100, halfway=50, -1s=5, base(self+peers+tally)=49, +1s=50 >= 50, median=+1s.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 5}, {base, 43}, {plusSec, 1}, {plusHour, 50}})),
        1s);

    // 50 byz LOW at -1h (exact half, lower-median tie wins).
    // total=100, halfway=50, -1h=50 >= 50, median=-1h.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusHour, 50}, {minusSec, 5}, {base, 43}, {plusSec, 1}})),
        -1h);

    // 51 byz HIGH at +1h (past threshold). Honest 48 = {-1s:5, base:42, +1s:1}.
    // total=100, halfway=50, -1s=5, base(self+peers+tally)=48, +1s=49, +1h=100 >= 50,
    // median=+1h.
    EXPECT_EQ(
        medianCloseOffset(make(base, {{minusSec, 5}, {base, 42}, {plusSec, 1}, {plusHour, 51}})),
        1h);
}

TEST(ConsensusTest, byzantine_close_time_no_quorum)
{
    using namespace csf;
    using namespace std::chrono;
    SCOPED_TRACE("byzantine close time without honest quorum");

    // When fault injection (partition / clog / throttle) thins a node's
    // *fresh* proposals down to just itself plus the Byzantine peer, the
    // close-time vote is taken over only 2 participants:
    // participantsNeeded(2,50)=1 and (2,75)=1, so the {honest:1, byz:1}
    // split is a tie. The lower-band tie-break in updateOurPositions resolves
    // the tie to the honest (earlier) time, so the lone honest node keeps its
    // own close time instead of adopting the Byzantine's +24h. An upper-band
    // tie-break would adopt +24h here.

    ConsensusParms const parms{};
    Sim sim;

    PeerGroup const honest = sim.createGroup(1);
    PeerGroup const byzantine = sim.createGroup(1);
    PeerGroup network = honest + byzantine;

    network.trust(network);
    network.connect(network, round<milliseconds>(0.2 * parms.ledgerGRANULARITY));

    // Each ledger closes in a few simulated seconds, so these limits fail a
    // stalled run instead of hanging it.
    constexpr int kMaxWarmUpLedgers = 50;
    constexpr auto kLedgerTimeLimit = 1min;

    Peer const* h = honest[0];
    for (int i = 0; h->lastClosedLedger.closeTimeResolution() >= parms.proposeFRESHNESS; ++i)
    {
        ASSERT_LT(i, kMaxWarmUpLedgers) << "close time resolution never refined";
        ASSERT_TRUE(runBounded(sim, network, 1, kLedgerTimeLimit));
    }
    ASSERT_TRUE(runBounded(sim, network, 2, 2 * kLedgerTimeLimit));

    NetClock::TimePoint const before = h->lastClosedLedger.closeTime();

    for (Peer* peer : byzantine)
        peer->clockSkew = 24h;

    ASSERT_TRUE(runBounded(sim, network, 1, kLedgerTimeLimit));

    // Even with only itself + the Byzantine in the vote, the honest node's
    // close time advances by ~one interval, never by the ~24h proposed.
    auto const advanced = h->lastClosedLedger.closeTime() - before;
    EXPECT_GE(advanced, 0s);
    EXPECT_LT(advanced, 1h);
}

}  // namespace xrpl::test
