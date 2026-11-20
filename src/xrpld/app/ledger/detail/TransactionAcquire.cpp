#include <xrpld/app/ledger/detail/TransactionAcquire.h>

#include <xrpld/app/ledger/ConsensusTransSetSF.h>
#include <xrpld/app/ledger/InboundTransactions.h>
#include <xrpld/app/ledger/detail/TimeoutCounter.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/PeerSet.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapAddNode.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace xrpl {

static constexpr auto kNormTimeouts = 4;
static constexpr auto kMaxTimeouts = 20;

TransactionAcquire::TransactionAcquire(
    Application& app,
    UInt256 const& hash,
    std::unique_ptr<PeerSet> peerSet,
    std::chrono::milliseconds retryInterval)
    : TimeoutCounter(
          app,
          hash,
          retryInterval,
          {.jobType = JtTxnData, .jobName = "TxAcq", .jobLimit = {}},
          app.getJournal("TransactionAcquire"))
    , peerSet_(std::move(peerSet))
{
    map_ = std::make_shared<SHAMap>(SHAMapType::TRANSACTION, hash, app_.getNodeFamily());
    map_->setUnbacked();
}

void
TransactionAcquire::done()
{
    // mtx_ is held, so this may only post real work rather than do it.

    if (failed_)
    {
        JLOG(journal_.debug()) << "Failed to acquire TX set " << hash_;
    }
    else if (!map_->setImmutable())
    {
        // trigger() verified the map before setting complete_ and mtx_ has been held since, and
        // nothing walks this map with the lock released, so it is still valid. UNREACHABLE for
        // that reason, with the flags still withdrawn, since UNREACHABLE need not stop here.
        // LCOV_EXCL_START
        // Withdraw complete_ alongside the failure, for trigger() and takeNodes(), which both
        // check complete_ before failed_.
        complete_ = false;
        failed_ = true;
        JLOG(journal_.debug()) << "Failed to acquire TX set " << hash_;
        UNREACHABLE("xrpl::TransactionAcquire::done : map is invalid");
        // LCOV_EXCL_STOP
    }
    else
    {
        JLOG(journal_.debug()) << "Acquired TX set " << hash_;

        UInt256 const& hash(hash_);
        std::shared_ptr<SHAMap> const& map(map_);
        auto const pap = &app_;
        // Note that, when we're in the process of shutting down, addJob()
        // may reject the request.  If that happens then giveSet() will
        // not be called.  That's fine.  According to David the giveSet() call
        // just updates the consensus and related structures when we acquire
        // a transaction set. No need to update them if we're shutting down.
        app_.getJobQueue().addJob(JtTxnData, "ComplAcquire", [pap, hash, map] {
            pap->getInboundTransactions().giveSet(hash, map, true);
        });
    }
}

void
TransactionAcquire::onTimer(bool const progress, ScopedLockType&)
{
    if (timeouts_ > kMaxTimeouts)
    {
        failed_ = true;
        done();
        return;
    }

    bool const askAgain{std::exchange(askOnTimer_, false)};
    // A reply that added nothing asks every peer only once a tick passes without progress, so the
    // peer being asked is not hedged against while it delivers.
    bool const afterDuplicate{!progress && std::exchange(askAfterDuplicate_, false)};
    if (askAgain || afterDuplicate || timeouts_ >= kNormTimeouts)
        trigger(nullptr);

    // A tick without progress also asks peers that did not announce the set. A hub that relays a
    // proposal it does not trust never announces the set, and an announcer may never send it.
    addPeers(
        peerSet_->getPeerIds().empty() ? startPeers_ : 1,
        progress ? PeerSet::Candidates::WithItem : PeerSet::Candidates::Any);
}

std::weak_ptr<TimeoutCounter>
TransactionAcquire::pmDowncast()
{
    return shared_from_this();
}

void
TransactionAcquire::trigger(std::shared_ptr<Peer> const& peer, bool const ask)
{
    if (complete_)
    {
        JLOG(journal_.info()) << "trigger after complete";
        return;
    }
    if (failed_)
    {
        JLOG(journal_.info()) << "trigger after fail";
        return;
    }

    if (!haveRoot_)
    {
        if (!ask)
            return;

        JLOG(journal_.trace()) << "TransactionAcquire::trigger " << (peer ? "havePeer" : "noPeer")
                               << " no root";
        protocol::TMGetLedger tmGL;
        tmGL.set_ledgerhash(hash_.begin(), hash_.size());
        tmGL.set_itype(protocol::liTS_CANDIDATE);
        tmGL.set_querydepth(3);  // We probably need the whole thing

        if (timeouts_ != 0)
            tmGL.set_querytype(protocol::qtINDIRECT);

        *tmGL.add_nodeids() = SHAMapNodeID().getRawString();
        sendLedgerDataRequest(app_, *peerSet_, hash_, tmGL, peer);
    }
    else if (!map_->isValid())
    {
        failed_ = true;
        done();
    }
    else
    {
        ConsensusTransSetSF sf(app_, app_.getTempNodeCache());
        // Without asking, only whether any node is missing matters.
        auto const nodes = map_->getMissingNodes(ask ? 256 : 1, &sf);

        if (nodes.empty())
        {
            if (map_->isValid())
            {
                complete_ = true;
            }
            else
            {
                failed_ = true;
            }

            done();
            return;
        }

        if (!ask)
            return;

        protocol::TMGetLedger tmGL;
        tmGL.set_ledgerhash(hash_.begin(), hash_.size());
        tmGL.set_itype(protocol::liTS_CANDIDATE);

        if (timeouts_ != 0)
            tmGL.set_querytype(protocol::qtINDIRECT);

        for (auto const& node : nodes)
        {
            *tmGL.add_nodeids() = node.first.getRawString();
        }
        sendLedgerDataRequest(app_, *peerSet_, hash_, tmGL, peer);
    }
}

SHAMapAddNode
TransactionAcquire::takeNodes(
    std::vector<std::pair<SHAMapNodeID, SHAMapTreeNodePtr>> data,
    std::shared_ptr<Peer> const& peer,
    bool const requested)
{
    ScopedLockType const sl(mtx_);

    if (complete_)
    {
        JLOG(journal_.trace()) << "TX set complete";
        return SHAMapAddNode();
    }

    if (failed_)
    {
        JLOG(journal_.trace()) << "TX set failed";
        return SHAMapAddNode();
    }

    try
    {
        if (data.empty())
            return SHAMapAddNode::invalid();

        ConsensusTransSetSF sf(app_, app_.getTempNodeCache());

        SHAMapAddNode san;
        for (auto& d : data)
        {
            if (d.first.isRoot())
            {
                if (haveRoot_)
                {
                    JLOG(journal_.debug()) << "Got root TXS node, already have it";
                    san.incDuplicate();
                }
                else if (
                    auto const result =
                        map_->addRootNode(SHAMapHash{hash_}, std::move(d.second), nullptr);
                    !result.isGood())
                {
                    JLOG(ledgerDataStream(journal_, requested))
                        << "TX acquire got bad root node for TX set " << hash_ << " from peer "
                        << peer->id();
                    return SHAMapAddNode::invalid();
                }
                else
                {
                    haveRoot_ = true;
                    san += result;
                }
            }
            else if (
                auto const result = map_->addKnownNode(d.first, std::move(d.second), &sf);
                !result.isGood())
            {
                JLOG(ledgerDataStream(journal_, requested))
                    << "TX acquire got bad non-root node " << d.first << " for TX set " << hash_
                    << " from peer " << peer->id();
                return SHAMapAddNode::invalid();
            }
            else
            {
                san += result;
            }
        }

        // Nodes already held are not progress. Another peer may have sent them first, so a reply
        // has the next tick without progress ask every peer once, however many copies arrive.
        // Hooking them can still attach missing nodes from the cache, so whether the set is now
        // complete is checked, without asking anyone.
        if (!san.isUseful())
        {
            if (requested)
                askAfterDuplicate_ = true;
            trigger(peer, false);
            return SHAMapAddNode::duplicate();
        }

        progress_ = true;
        // Only a peer whose data answers a request is asked for the rest; otherwise the next tick
        // asks every peer.
        askOnTimer_ = !requested;
        trigger(peer, requested);
        return SHAMapAddNode::useful();
    }
    catch (std::exception const& ex)
    {
        JLOG(ledgerDataStream(journal_, requested, beast::Severity::Error))
            << "Peer " << peer->id() << " sent us junky transaction node data: " << ex.what();
        return SHAMapAddNode::invalid();
    }
}

void
TransactionAcquire::addPeers(std::size_t limit, PeerSet::Candidates const candidates)
{
    peerSet_->addPeers(
        limit,
        [this](auto peer) { return peer->hasTxSet(hash_); },
        candidates,
        [this](auto peer) { trigger(peer); });
}

void
TransactionAcquire::init(int numPeers)
{
    ScopedLockType sl(mtx_);

    startPeers_ = static_cast<std::size_t>(numPeers);
    addPeers(startPeers_, PeerSet::Candidates::WithItem);

    setTimer(sl);
}

bool
TransactionAcquire::wantsNodes() const
{
    // A held lock means a job is taking nodes or the timer is running, so the set is almost
    // certainly still being acquired; takeNodes() checks again under the lock.
    ScopedLockType const sl{mtx_, std::try_to_lock};
    if (!sl.owns_lock())
        return true;
    return !isDone();
}

void
TransactionAcquire::stillNeed()
{
    ScopedLockType sl(mtx_);

    timeouts_ = std::min<int>(timeouts_, kNormTimeouts);

    // A running acquisition keeps the wait it has, rather than restarting it for every consensus
    // round that asks for the set again.
    if (!failed_)
        return;

    failed_ = false;

    // setTimer() replaces any pending wait; a timer job already queued re-arms this same timer, so
    // one chain remains.
    setTimer(sl);
}

}  // namespace xrpl
