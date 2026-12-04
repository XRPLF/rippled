#include <xrpld/app/ledger/InboundLedger.h>

#include <xrpld/app/ledger/AccountStateSF.h>
#include <xrpld/app/ledger/AcquireStats.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerNodeHelpers.h>
#include <xrpld/app/ledger/TransactionStateSF.h>
#include <xrpld/app/ledger/detail/LedgerSpanNames.h>
#include <xrpld/app/ledger/detail/TimeoutCounter.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/PeerSet.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/entries/FeeSettingsEntry.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>  // IWYU pragma: keep
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/SystemParameters.h>  // IWYU pragma: keep
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/shamap/SHAMapNodeID.h>
#include <xrpl/shamap/SHAMapSyncFilter.h>
#include <xrpl/telemetry/SpanGuard.h>
#include <xrpl/telemetry/SpanNames.h>

#include <boost/iterator/function_output_iterator.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl {

static constexpr auto kPeerCountStart = 5;           // Number of peers to start with
static constexpr auto kPeerCountAdd = 3;             // Number of peers to add on a timeout
static constexpr auto kLedgerTimeoutRetriesMax = 6;  // how many timeouts before we give up
static constexpr auto kLedgerBecomeAggressiveThreshold =
    4;                                          // how many timeouts before we get aggressive
static constexpr auto kMissingNodesFind = 256;  // Number of nodes to find initially
static constexpr auto kReqNodesReply = 128;     // Number of nodes to request for a reply
static constexpr auto kReqNodes = 12;           // Number of nodes to request blindly

InboundLedger::InboundLedger(
    Application& app,
    UInt256 const& hash,
    std::uint32_t seq,
    Reason reason,
    ClockType& clock,
    std::unique_ptr<PeerSet> peerSet,
    std::chrono::milliseconds retryInterval)
    : TimeoutCounter(
          app,
          hash,
          retryInterval,
          {
              .jobType = JtLedgerData,
              .jobName = TimeoutCounter::kLedgerAcquireJobName,
              .jobLimit = 5,
          },
          app.getJournal("InboundLedger"))
    , clock_(clock)
    , seq_(seq)
    , reason_(reason)
    , peerSet_(std::move(peerSet))
{
    JLOG(journal_.trace()) << "Acquiring ledger " << hash_;
    touch();
}

void
InboundLedger::init(ScopedLockType& collectionLock)
{
    ScopedLockType sl(mtx_);
    collectionLock.unlock();

    // Span the acquire lifecycle so back-fill / fork-recovery cost is
    // observable. Finalized in done() with the outcome and timeout count.
    {
        using namespace telemetry;
        // acquireSpan_ is emplaced here but reset() on a JtLedgerData worker
        // thread. A SpanGuard is thread-free (owns no thread-local Scope), so it
        // can be created here and destroyed on the worker with no scope to strip.
        acquireSpan_.emplace(
            SpanGuard::span(TraceCategory::Ledger, seg::ledger, ledger_span::op::acquire));
        if (*acquireSpan_)
        {
            acquireSpan_->setAttribute(ledger_span::attr::ledgerSeq, static_cast<int64_t>(seq_));
            // Map the acquire reason to its span-attribute value. A switch
            // keeps the mapping flat and exhaustive over the Reason enum.
            std::string_view reasonVal = ledger_span::val::generic;
            switch (reason_)
            {
                case Reason::HISTORY:
                    reasonVal = ledger_span::val::history;
                    break;
                case Reason::CONSENSUS:
                    reasonVal = ledger_span::val::consensus;
                    break;
                case Reason::GENERIC:
                    break;
            }
            acquireSpan_->setAttribute(ledger_span::attr::acquireReason, reasonVal);
        }
    }

    tryDB(app_.getNodeFamily().db());
    // done() is what wakes whatever is waiting and records the hash in recentFailures_.
    if (failed_)
    {
        done();
        return;
    }

    if (!complete_)
    {
        addPeers();
        queueJob(sl);
        return;
    }

    JLOG(journal_.debug()) << "Acquiring ledger we already have in "
                           << " local store. " << hash_;
    XRPL_ASSERT(
        ledger_->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*ledger_),
        "xrpl::InboundLedger::init : valid ledger fees");
    // tryDB() verified both maps before setting complete_ and mtx_ has been held since, so
    // nothing can have invalidated them.
    if (!ledger_->setImmutable())
    {
        // LCOV_EXCL_START
        // Recorded before the UNREACHABLE, which is not guaranteed to stop here.
        // Withdrawn as well as failed, to match done() and TransactionAcquire::done(),
        // for a caller that checks complete_ before failed_.
        complete_ = false;
        failed_ = true;
        done();
        UNREACHABLE("xrpl::InboundLedger::init : map is invalid");
        return;
        // LCOV_EXCL_STOP
    }

    // The local store satisfied the whole acquisition, so this is a genuine
    // completion. It is counted here rather than by calling done(), because
    // done() drives the state machine (it stores the ledger, dispatches
    // AcqDone, and would double-store on the paths below) and a counter must
    // not change behaviour. recordCompletionOnce() is idempotent, so if
    // done() is later reached for this same object the count stays at one.
    recordCompletionOnce();

    if (reason_ == Reason::HISTORY)
        return;

    app_.getLedgerMaster().storeLedger(ledger_);

    // Check if this could be a newer fully-validated ledger
    if (reason_ == Reason::CONSENSUS)
        app_.getLedgerMaster().checkAccept(ledger_);
}

std::size_t
InboundLedger::getPeerCount() const
{
    auto const& peerIds = peerSet_->getPeerIds();
    return std::ranges::count_if(
        peerIds, [this](auto id) { return (app_.getOverlay().findPeerByShortID(id) != nullptr); });
}

void
InboundLedger::update(std::uint32_t seq)
{
    ScopedLockType const sl(mtx_);

    // If we didn't know the sequence number, but now do, save it
    if ((seq != 0) && (seq_ == 0))
        seq_ = seq;

    // Prevent this from being swept
    touch();
}

bool
InboundLedger::checkLocal()
{
    ScopedLockType const sl(mtx_);
    if (!isDone())
    {
        if (ledger_)
        {
            tryDB(ledger_->stateMap().family().db());
        }
        else
        {
            tryDB(app_.getNodeFamily().db());
        }
        if (failed_ || complete_)
        {
            done();
            return true;
        }
    }
    return false;
}

InboundLedger::~InboundLedger()
{
    // Save any received AS data not processed. It could be useful
    // for populating a different ledger
    for (auto const& entry : receivedData_)
    {
        if (entry.second->type() == protocol::liAS_NODE)
            app_.getInboundLedgers().gotStaleData(entry.second);
    }
    if (!isDone())
    {
        // Partial work means a map was partly built and is now discarded, so
        // the whole acquisition has to start over. That is the expensive case,
        // so it is counted apart from a cheap abort that had nothing yet.
        app_.getAcquireStats().recordAbort(haveHeader_ || haveState_ || haveTransactions_);

        // Mark the span so an abandoned acquisition is distinguishable from one
        // that was still in flight when the trace was read. Without this the
        // span still ends (the guard's destructor calls End()) but carries only
        // the attributes set at construction, and the collector's spanmetrics
        // `outcome` dimension has nothing to group these under.
        //
        // peer_count is deliberately NOT recorded here, unlike done(): reading
        // it goes through getPeerCount() -> app_.getOverlay(), and a destructor
        // must not depend on Overlay still existing. InboundLedgers::stop()
        // normally clears the map while Overlay is alive, but a shared_ptr held
        // past that point would destroy this object after Overlay is gone.
        if (acquireSpan_ && *acquireSpan_)
        {
            using namespace telemetry;
            acquireSpan_->setAttribute(
                ledger_span::attr::outcome, std::string_view(ledger_span::val::aborted));
            acquireSpan_->setAttribute(
                ledger_span::attr::timeouts, static_cast<int64_t>(timeouts_));
        }

        JLOG(journal_.debug()) << "Acquire " << hash_ << " abort "
                               << ((timeouts_ == 0) ? std::string()
                                                    : (std::string("timeouts:") +
                                                       std::to_string(timeouts_) + " "))
                               << stats_.get();
    }
}

static std::vector<UInt256>
neededHashes(UInt256 const& root, SHAMap& map, int max, SHAMapSyncFilter const* filter)
{
    std::vector<UInt256> ret;

    if (!root.isZero())
    {
        if (map.getHash().isZero())
        {
            ret.push_back(root);
        }
        else
        {
            auto const mn = map.getMissingNodes(max, filter);
            ret.reserve(mn.size());
            for (auto const& n : mn)
                ret.push_back(n.second);
        }
    }

    return ret;
}

std::vector<UInt256>
InboundLedger::neededTxHashes(int max, SHAMapSyncFilter const* filter) const
{
    return neededHashes(ledger_->header().txHash, ledger_->txMap(), max, filter);
}

std::vector<UInt256>
InboundLedger::neededStateHashes(int max, SHAMapSyncFilter const* filter) const
{
    return neededHashes(ledger_->header().accountHash, ledger_->stateMap(), max, filter);
}

// See how much of the ledger data is stored locally
// Data found in a fetch pack will be stored
void
InboundLedger::tryDB(node_store::Database& srcDB)
{
    if (!haveHeader_)
    {
        auto const makeLedger = [&, this](Blob const& data) {
            JLOG(journal_.trace()) << "Ledger header found in fetch pack";
            Rules const rules{app_.config().features};
            ledger_ = std::make_shared<Ledger>(
                deserializePrefixedHeader(makeSlice(data)), rules, app_.getNodeFamily());
            if (ledger_->header().hash != hash_ || (seq_ != 0 && seq_ != ledger_->header().seq))
            {
                // We know for a fact the ledger can never be acquired
                JLOG(journal_.warn())
                    << "hash " << hash_ << " seq " << std::to_string(seq_) << " cannot be a ledger";
                ledger_.reset();
                failed_ = true;
                return;
            }

            // A zero account hash cannot be a ledger either. The helper sets failed_ and drops the
            // ledger, so the callers below store and publish nothing for such a header.
            failOnZeroAccountHash();
        };

        // Try to fetch the ledger header from the DB
        if (auto const nodeObject = srcDB.fetchNodeObject(hash_, seq_))
        {
            JLOG(journal_.trace()) << "Ledger header found in local store";

            makeLedger(nodeObject->getData());
            if (failed_)
                return;

            // Store the ledger header if the source and destination differ
            auto& dstDB{ledger_->stateMap().family().db()};
            if (std::addressof(dstDB) != std::addressof(srcDB))
            {
                Blob blob{nodeObject->getData()};
                dstDB.store(NodeObjectType::Ledger, std::move(blob), hash_, ledger_->header().seq);
            }
        }
        else
        {
            // Try to fetch the ledger header from a fetch pack
            auto data = app_.getLedgerMaster().getFetchPack(hash_);
            if (!data)
                return;

            JLOG(journal_.trace()) << "Ledger header found in fetch pack";

            makeLedger(*data);
            if (failed_)
                return;

            // Store the ledger header in the ledger's database
            ledger_->stateMap().family().db().store(
                NodeObjectType::Ledger, std::move(*data), hash_, ledger_->header().seq);
        }

        if (seq_ == 0)
            seq_ = ledger_->header().seq;
        ledger_->stateMap().setLedgerSeq(seq_);
        ledger_->txMap().setLedgerSeq(seq_);
        haveHeader_ = true;
    }

    if (!haveTransactions_)
    {
        if (ledger_->header().txHash.isZero())
        {
            JLOG(journal_.trace()) << "No TXNs to fetch";
            haveTransactions_ = true;
        }
        else
        {
            TransactionStateSF filter(ledger_->txMap().family().db(), app_.getLedgerMaster());
            if (ledger_->txMap().fetchRoot(SHAMapHash{ledger_->header().txHash}, &filter))
            {
                if (neededTxHashes(1, &filter).empty())
                {
                    JLOG(journal_.trace()) << "Had full txn map locally";
                    haveTransactions_ = true;
                }
            }
        }
    }

    if (!haveState_)
    {
        AccountStateSF filter(ledger_->stateMap().family().db(), app_.getLedgerMaster());
        if (ledger_->stateMap().fetchRoot(SHAMapHash{ledger_->header().accountHash}, &filter))
        {
            if (neededStateHashes(1, &filter).empty())
            {
                JLOG(journal_.trace()) << "Had full AS map locally";
                haveState_ = true;
            }
        }
    }

    if (haveTransactions_ && haveState_)
    {
        XRPL_ASSERT(
            ledger_->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*ledger_),
            "xrpl::InboundLedger::tryDB : valid ledger fees");
        // Settled before complete_ is published, so a caller that reads the flag never sees a
        // ledger this function has not finished with.
        if (!ledger_->setImmutable())
        {
            JLOG(journal_.warn()) << "Ledger " << hash_ << " found locally is invalid";
            failed_ = true;
            return;
        }

        JLOG(journal_.debug()) << "Had everything locally";
        complete_ = true;
    }
}

/**
 * Called with a lock by the PeerSet when the timer expires
 */
void
InboundLedger::onTimer(bool wasProgress, ScopedLockType&)
{
    recentNodes_.clear();

    if (isDone())
    {
        JLOG(journal_.info()) << "Already done " << hash_;
        return;
    }

    if (timeouts_ > kLedgerTimeoutRetriesMax)
    {
        app_.getAcquireStats().recordGiveUp();
        if (seq_ != 0)
        {
            JLOG(journal_.warn()) << timeouts_ << " timeouts for ledger " << seq_;
        }
        else
        {
            JLOG(journal_.warn()) << timeouts_ << " timeouts for ledger " << hash_;
        }
        failed_ = true;
        done();
        return;
    }

    if (!wasProgress)
    {
        checkLocal();

        byHash_ = true;

        std::size_t const pc = getPeerCount();
        JLOG(journal_.debug()) << "No progress(" << pc << ") for ledger " << hash_;

        // addPeers triggers if the reason is not HISTORY
        // So if the reason IS HISTORY, need to trigger after we add
        // otherwise, we need to trigger before we add
        // so each peer gets triggered once
        if (reason_ != Reason::HISTORY)
            trigger(nullptr, TriggerReason::Timeout);
        addPeers();
        if (reason_ == Reason::HISTORY)
            trigger(nullptr, TriggerReason::Timeout);
    }
}

/**
 * Add more peers to the set, if possible
 */
void
InboundLedger::addPeers()
{
    peerSet_->addPeers(
        (getPeerCount() == 0) ? kPeerCountStart : kPeerCountAdd,
        [this](auto peer) { return peer->hasLedger(hash_, seq_); },
        [this](auto peer) {
            // For historical nodes, do not trigger too soon
            // since a fetch pack is probably coming
            if (reason_ != Reason::HISTORY)
                trigger(peer, TriggerReason::Added);
        });
}

std::weak_ptr<TimeoutCounter>
InboundLedger::pmDowncast()
{
    return shared_from_this();
}

void
InboundLedger::recordCompletionOnce()
{
    // A failed or still-running acquisition is not a completion. Checked here
    // rather than at each caller so both exits share one definition of
    // success.
    if (!complete_ || failed_)
        return;

    // The latch, not the counter, is what makes this idempotent: the two
    // exits that finish an acquisition are independent, and either can run
    // first.
    if (completionCounted_)
        return;

    completionCounted_ = true;
    app_.getAcquireStats().recordCompletion();
}

void
InboundLedger::done()
{
    if (signaled_)
        return;

    signaled_ = true;
    touch();

    // Settled before the outcome below is logged or acted on, so nothing reports a ledger this
    // function has since refused.
    if (complete_ && !failed_ && ledger_)
    {
        XRPL_ASSERT(
            ledger_->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*ledger_),
            "xrpl::InboundLedger::done : valid ledger fees");
        // Recovers rather than asserting: peer data produces this verdict, so a caller cannot know
        // its map is still sound. Recovering rather than asserting is therefore the contract.
        // Best-effort even so: setInvalid() outranks Immutable, so a walk that reaches the verdict
        // after both maps have been settled leaves an immutable ledger with an invalid map. It
        // narrows the window rather than closing it.
        if (!ledger_->setImmutable())
        {
            JLOG(journal_.warn()) << "Acquired ledger " << hash_ << " is invalid";
            // Withdrawn as well as failed, so a caller that already read complete_ - or that checks
            // it before failed_ - cannot go on treating this ledger as delivered.
            complete_ = false;
            failed_ = true;
        }
        else
        {
            switch (reason_)
            {
                case Reason::HISTORY:
                    app_.getInboundLedgers().onLedgerFetched();
                    break;
                default:
                    app_.getLedgerMaster().storeLedger(ledger_);
                    break;
            }
        }
    }

    // done() is the funnel every peer-driven outcome passes through, but not
    // every outcome: init() can satisfy an acquisition from the local store
    // and return without reaching here. Both call the same idempotent helper
    // so each completion is counted exactly once. failed_ outcomes are
    // excluded; the give-up path counts those itself.
    recordCompletionOnce();

    // Finalize the acquire span with the outcome, timeout count, and peer
    // count. Keep it active as the ambient context across the finalize and
    // the outcome log below so that log line carries the span's trace_id.
    // The activation is non-owning; acquireSpan_ still owns the span. The
    // activation pops at the end of this block (restoring the prior context)
    // while acquireSpan_ is still alive, then reset() ends the span.
    {
        auto const acquireActivation = telemetry::activateIfLive(acquireSpan_);
        if (acquireSpan_ && *acquireSpan_)
        {
            using namespace telemetry;
            acquireSpan_->setAttribute(
                ledger_span::attr::outcome,
                failed_ ? std::string_view(ledger_span::val::failed)
                        : std::string_view(ledger_span::val::complete));
            acquireSpan_->setAttribute(
                ledger_span::attr::timeouts, static_cast<int64_t>(timeouts_));
            acquireSpan_->setAttribute(
                ledger_span::attr::peerCount, static_cast<int64_t>(getPeerCount()));

            // Only the failure path gets an Error status. Success is left Unset
            // rather than Ok: per the OpenTelemetry spec, Ok is reserved for an
            // application deliberately asserting verified success, and
            // instrumentation should not set it. The abort path in the
            // destructor is also left Unset, because a clean shutdown clears
            // every in-flight acquisition and would otherwise report an error
            // on every stop.
            if (failed_)
                acquireSpan_->setError("ledger acquisition gave up");
        }

        JLOG(journal_.debug()) << "Acquire " << hash_ << (failed_ ? " fail " : " ")
                               << ((timeouts_ == 0) ? std::string()
                                                    : (std::string("timeouts:") +
                                                       std::to_string(timeouts_) + " "))
                               << stats_.get();
        // acquireActivation pops here, before the span is ended below.
    }
    // End the acquire span after its outcome log. Unconditional so the span
    // never leaks even when it was inactive.
    acquireSpan_.reset();

    XRPL_ASSERT(complete_ || failed_, "xrpl::InboundLedger::done : complete or failed");

    // mtx_ is held, so this may only post the work rather than do it.
    app_.getJobQueue().addJob(JtLedgerData, "AcqDone", [self = shared_from_this()] {
        if (self->complete_ && !self->failed_)
        {
            self->app_.getLedgerMaster().checkAccept(self->getLedger());
            self->app_.getLedgerMaster().tryAdvance();
        }
        else
        {
            self->app_.getInboundLedgers().logFailure(self->hash_, self->seq_);
        }
    });
}

/**
 * Request more nodes, perhaps from a specific peer
 */
void
InboundLedger::trigger(std::shared_ptr<Peer> const& peer, TriggerReason reason)
{
    ScopedLockType sl(mtx_);

    if (isDone())
    {
        JLOG(journal_.debug()) << "Trigger on ledger: " << hash_ << (complete_ ? " completed" : "")
                               << (failed_ ? " failed" : "");
        return;
    }

    if (auto const stream = journal_.debug())
    {
        std::stringstream ss;
        ss << "Trigger acquiring ledger " << hash_;
        if (peer)
            ss << " from " << peer;

        if (complete_ || failed_)
        {
            ss << " complete=" << complete_ << " failed=" << failed_;
        }
        else
        {
            ss << " header=" << haveHeader_ << " tx=" << haveTransactions_ << " as=" << haveState_;
        }
        stream << ss.str();
    }

    if (!haveHeader_)
    {
        tryDB(app_.getNodeFamily().db());
        if (failed_)
        {
            JLOG(journal_.warn()) << " failed local for " << hash_;
            done();
            return;
        }
    }

    protocol::TMGetLedger tmGL;
    tmGL.set_ledgerhash(hash_.begin(), hash_.size());

    if (timeouts_ != 0)
    {
        // Be more aggressive if we've timed out at least once
        tmGL.set_querytype(protocol::qtINDIRECT);

        if (!progress_ && !failed_ && byHash_ && (timeouts_ > kLedgerBecomeAggressiveThreshold))
        {
            auto const need = getNeededHashes();

            if (!need.empty())
            {
                protocol::TMGetObjectByHash tmBH;
                bool typeSet = false;
                tmBH.set_query(true);
                tmBH.set_ledgerhash(hash_.begin(), hash_.size());
                for (auto const& p : need)
                {
                    JLOG(journal_.debug()) << "Want: " << p.second;

                    if (!typeSet)
                    {
                        tmBH.set_type(p.first);
                        typeSet = true;
                    }

                    if (p.first == tmBH.type())
                    {
                        protocol::TMIndexedObject* io = tmBH.add_objects();
                        io->set_hash(p.second.begin(), p.second.size());
                        if (seq_ != 0)
                            io->set_ledgerseq(seq_);
                    }
                }

                auto packet = std::make_shared<Message>(tmBH, protocol::mtGET_OBJECTS);
                auto const& peerIds = peerSet_->getPeerIds();
                std::ranges::for_each(peerIds, [this, &packet](auto id) {
                    if (auto const p = app_.getOverlay().findPeerByShortID(id))
                    {
                        byHash_ = false;
                        p->send(packet);
                    }
                });
            }
            else
            {
                JLOG(journal_.info()) << "getNeededHashes says acquire is complete";
                haveHeader_ = true;
                haveTransactions_ = true;
                haveState_ = true;
                complete_ = true;
            }
        }
    }

    // We can't do much without the header data because we don't know the
    // state or transaction root hashes.
    if (!haveHeader_ && !failed_)
    {
        tmGL.set_itype(protocol::liBASE);
        if (seq_ != 0)
            tmGL.set_ledgerseq(seq_);
        JLOG(journal_.trace()) << "Sending header request to "
                               << (peer ? "selected peer" : "all peers");
        peerSet_->sendRequest(tmGL, peer);
        return;
    }

    if (ledger_)
        tmGL.set_ledgerseq(ledger_->header().seq);

    if (reason != TriggerReason::Reply)
    {
        // If we're querying blind, don't query deep
        tmGL.set_querydepth(0);
    }
    else if (peer && peer->isHighLatency())
    {
        // If the peer has high latency, query extra deep
        tmGL.set_querydepth(2);
    }
    else
    {
        tmGL.set_querydepth(1);
    }

    // Get the state data first because it's the most likely to be useful
    // if we wind up abandoning this fetch.
    if (haveHeader_ && !haveState_ && !failed_)
    {
        XRPL_ASSERT(
            ledger_,
            "xrpl::InboundLedger::trigger : non-null ledger to read state "
            "from");

        if (!ledger_->stateMap().isValid())
        {
            failed_ = true;
        }
        else if (ledger_->stateMap().getHash().isZero())
        {
            // we need the root node
            tmGL.set_itype(protocol::liAS_NODE);
            *tmGL.add_nodeids() = SHAMapNodeID().getRawString();
            JLOG(journal_.trace())
                << "Sending AS root request to " << (peer ? "selected peer" : "all peers");
            peerSet_->sendRequest(tmGL, peer);
            return;
        }
        else
        {
            AccountStateSF filter(ledger_->stateMap().family().db(), app_.getLedgerMaster());

            // Release the lock while we process the large state map
            sl.unlock();
            auto nodes = ledger_->stateMap().getMissingNodes(kMissingNodesFind, &filter);
            sl.lock();

            // Make sure nothing happened while we released the lock
            if (!failed_ && !complete_ && !haveState_)
            {
                if (nodes.empty())
                {
                    if (!ledger_->stateMap().isValid())
                    {
                        failed_ = true;
                    }
                    else
                    {
                        haveState_ = true;

                        if (haveTransactions_)
                            complete_ = true;
                    }
                }
                else
                {
                    filterNodes(nodes, reason);

                    if (!nodes.empty())
                    {
                        tmGL.set_itype(protocol::liAS_NODE);
                        for (auto const& id : nodes)
                        {
                            *tmGL.add_nodeids() = id.first.getRawString();
                        }

                        JLOG(journal_.trace()) << "Sending AS node request (" << nodes.size()
                                               << ") to " << (peer ? "selected peer" : "all peers");
                        peerSet_->sendRequest(tmGL, peer);
                        return;
                    }

                    JLOG(journal_.trace()) << "All AS nodes filtered";
                }
            }
        }
    }

    if (haveHeader_ && !haveTransactions_ && !failed_)
    {
        XRPL_ASSERT(
            ledger_,
            "xrpl::InboundLedger::trigger : non-null ledger to read "
            "transactions from");

        if (!ledger_->txMap().isValid())
        {
            failed_ = true;
        }
        else if (ledger_->txMap().getHash().isZero())
        {
            // we need the root node
            tmGL.set_itype(protocol::liTX_NODE);
            *tmGL.add_nodeids() = SHAMapNodeID().getRawString();
            JLOG(journal_.trace())
                << "Sending TX root request to " << (peer ? "selected peer" : "all peers");
            peerSet_->sendRequest(tmGL, peer);
            return;
        }
        else
        {
            TransactionStateSF filter(ledger_->txMap().family().db(), app_.getLedgerMaster());

            auto nodes = ledger_->txMap().getMissingNodes(kMissingNodesFind, &filter);

            if (nodes.empty())
            {
                if (!ledger_->txMap().isValid())
                {
                    failed_ = true;
                }
                else
                {
                    haveTransactions_ = true;

                    if (haveState_)
                        complete_ = true;
                }
            }
            else
            {
                filterNodes(nodes, reason);

                if (!nodes.empty())
                {
                    tmGL.set_itype(protocol::liTX_NODE);
                    for (auto const& n : nodes)
                    {
                        *tmGL.add_nodeids() = n.first.getRawString();
                    }
                    JLOG(journal_.trace()) << "Sending TX node request (" << nodes.size() << ") to "
                                           << (peer ? "selected peer" : "all peers");
                    peerSet_->sendRequest(tmGL, peer);
                    return;
                }

                JLOG(journal_.trace()) << "All TX nodes filtered";
            }
        }
    }

    if (complete_ || failed_)
    {
        JLOG(journal_.debug()) << "Done:" << (complete_ ? " complete" : "")
                               << (failed_ ? " failed " : " ") << ledger_->header().seq;
        // Called with mtx_ still held, so the flags done() writes are not written unlocked; mtx_
        // is recursive, so a caller that already holds it further up is unaffected.
        done();
    }
}

void
InboundLedger::filterNodes(
    std::vector<std::pair<SHAMapNodeID, UInt256>>& nodes,
    TriggerReason reason)
{
    // Sort nodes so that the ones we haven't recently
    // requested come before the ones we have.
    auto const dup = std::ranges::stable_partition(
        nodes, [this](auto const& item) { return recentNodes_.count(item.second) == 0; });

    // If everything is a duplicate we don't want to send
    // any query at all except on a timeout where we need
    // to query everyone:
    if (dup.begin() == nodes.begin())
    {
        JLOG(journal_.trace()) << "filterNodes: all duplicates";

        if (reason != TriggerReason::Timeout)
        {
            nodes.clear();
            return;
        }
    }
    else
    {
        JLOG(journal_.trace()) << "filterNodes: pruning duplicates";

        nodes.erase(dup.begin(), dup.end());
    }

    std::size_t const limit = (reason == TriggerReason::Reply) ? kReqNodesReply : kReqNodes;

    if (nodes.size() > limit)
        nodes.resize(limit);

    for (auto const& n : nodes)
        recentNodes_.insert(n.second);
}

bool
InboundLedger::failOnZeroAccountHash()
{
    bool const zero = ledger_->header().accountHash.isZero();
    SOMETIMES(zero, "xrpl::InboundLedger::failOnZeroAccountHash : zero account hash");
    if (!zero)
        return false;

    JLOG(journal_.warn()) << "We are acquiring a ledger with a zero account hash: " << hash_;
    failed_ = true;
    ledger_.reset();
    return true;
}

/**
 * Build the ledger from a header a peer supplied. Call with mtx_ held.
 *
 * @param data The serialized header, without a hash prefix.
 * @return False for a header other than the one asked for. True otherwise,
 *         also when the header cannot name a ledger, and then failed_ is set,
 *         ledger_ is null, haveHeader_ stays false, and the caller calls done().
 */
bool
InboundLedger::takeHeader(std::string_view data)
{
    JLOG(journal_.trace()) << "got header acquiring ledger " << hash_;

    if (complete_ || failed_ || haveHeader_)
        return true;

    auto* f = &app_.getNodeFamily();
    Rules const rules{app_.config().features};
    ledger_ = std::make_shared<Ledger>(deserializeHeader(makeSlice(data)), rules, *f);
    if (ledger_->header().hash != hash_ || (seq_ != 0 && seq_ != ledger_->header().seq))
    {
        JLOG(journal_.warn()) << "Acquire hash mismatch: " << ledger_->header().hash
                              << "!=" << hash_;
        ledger_.reset();
        return false;
    }

    // The header is the one asked for, so the peer is not charged and the caller reads failed_.
    // The helper drops the ledger, and haveHeader_ stays false, as tryDB() leaves them.
    if (failOnZeroAccountHash())
        return true;

    if (seq_ == 0)
        seq_ = ledger_->header().seq;
    ledger_->stateMap().setLedgerSeq(seq_);
    ledger_->txMap().setLedgerSeq(seq_);
    haveHeader_ = true;

    Serializer s(data.size() + 4);
    s.add32(HashPrefix::LedgerMaster);
    s.addRaw(data.data(), data.size());
    f->db().store(NodeObjectType::Ledger, std::move(s.modData()), hash_, seq_);

    if (ledger_->header().txHash.isZero())
        haveTransactions_ = true;

    ledger_->txMap().setSynching();
    ledger_->stateMap().setSynching();

    return true;
}

/**
 * Process node data received from a peer
 * Call with a lock
 */
void
InboundLedger::receiveNode(
    std::shared_ptr<Peer> const& peer,
    protocol::TMLedgerData const& packet,
    SHAMapAddNode& san)
{
    if (!haveHeader_)
    {
        JLOG(journal_.warn()) << "Missing ledger header";
        san.incInvalid();
        return;
    }
    if (packet.type() == protocol::liTX_NODE)
    {
        if (haveTransactions_ || failed_)
        {
            san.incDuplicate();
            return;
        }
    }
    else if (haveState_ || failed_)
    {
        san.incDuplicate();
        return;
    }

    auto [map, rootHash, filter] =
        [&] -> std::tuple<SHAMap&, SHAMapHash, std::unique_ptr<SHAMapSyncFilter>> {
        if (packet.type() == protocol::liTX_NODE)
        {
            return {
                ledger_->txMap(),
                SHAMapHash{ledger_->header().txHash},
                std::make_unique<TransactionStateSF>(
                    ledger_->txMap().family().db(), app_.getLedgerMaster())};
        }
        return {
            ledger_->stateMap(),
            SHAMapHash{ledger_->header().accountHash},
            std::make_unique<AccountStateSF>(
                ledger_->stateMap().family().db(), app_.getLedgerMaster())};
    }();

    try
    {
        auto const f = filter.get();

        for (auto const& ledgerNode : packet.nodes())
        {
            auto treeNode = getTreeNode(ledgerNode.nodedata());
            if (!treeNode)
            {
                JLOG(journal_.warn())
                    << "Got invalid node data for ledger " << hash_ << " from peer " << peer->id();
                peer->charge(resource::kFeeInvalidData, "ledger_node.node_data invalid");
                san.incInvalid();
                return;
            }

            auto const nodeID = getSHAMapNodeID(ledgerNode, *treeNode);
            if (!nodeID)
            {
                JLOG(journal_.warn())
                    << "Got invalid node id for ledger " << hash_ << " from peer " << peer->id();
                peer->charge(resource::kFeeInvalidData, "ledger_node.node_id invalid");
                san.incInvalid();
                return;
            }

            auto const result = nodeID->isRoot()
                ? map.addRootNode(rootHash, std::move(treeNode), f)
                : map.addKnownNode(*nodeID, std::move(treeNode), f);
            san += result;

            if (result.isInvalid())
            {
                JLOG(journal_.warn()) << "Got invalid node " << *nodeID << " for ledger " << hash_
                                      << " from peer " << peer->id();
                peer->charge(resource::kFeeInvalidData, "ledger_node invalid");
                return;
            }
        }
    }
    catch (std::exception const& e)
    {
        // If we get here it is not necessarily because the node was bad, so don't charge the peer.
        JLOG(journal_.error()) << "Could not process node for ledger " << hash_ << " from peer "
                               << peer->id() << ": " << e.what();
        san.incInvalid();
        return;
    }

    if (!map.isSynching())
    {
        if (packet.type() == protocol::liTX_NODE)
        {
            haveTransactions_ = true;
        }
        else
        {
            haveState_ = true;
        }

        if (haveTransactions_ && haveState_)
        {
            complete_ = true;
            done();
        }
    }
}

/**
 * Process AS root node received from a peer
 * Call with a lock
 */
bool
InboundLedger::takeAsRootNode(std::string_view data, SHAMapAddNode& san)
{
    if (failed_ || haveState_)
    {
        san.incDuplicate();
        return true;
    }

    if (!haveHeader_)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::InboundLedger::takeAsRootNode : no ledger header");
        return false;
        // LCOV_EXCL_STOP
    }

    auto treeNode = getTreeNode(data);
    if (!treeNode)
    {
        JLOG(journal_.warn()) << "Got invalid AS root node data for ledger " << hash_;
        san.incInvalid();
        return false;
    }

    AccountStateSF filter(ledger_->stateMap().family().db(), app_.getLedgerMaster());
    auto const result = ledger_->stateMap().addRootNode(
        SHAMapHash{ledger_->header().accountHash}, std::move(treeNode), &filter);
    san += result;
    return !result.isInvalid();
}

/**
 * Process AS root node received from a peer
 * Call with a lock
 */
bool
InboundLedger::takeTxRootNode(std::string_view data, SHAMapAddNode& san)
{
    if (failed_ || haveTransactions_)
    {
        san.incDuplicate();
        return true;
    }

    if (!haveHeader_)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::InboundLedger::takeTxRootNode : no ledger header");
        return false;
        // LCOV_EXCL_STOP
    }

    auto treeNode = getTreeNode(data);
    if (!treeNode)
    {
        JLOG(journal_.warn()) << "Got invalid TX root node data for ledger " << hash_;
        san.incInvalid();
        return false;
    }

    TransactionStateSF filter(ledger_->txMap().family().db(), app_.getLedgerMaster());
    auto const result = ledger_->txMap().addRootNode(
        SHAMapHash{ledger_->header().txHash}, std::move(treeNode), &filter);
    san += result;
    return !result.isInvalid();
}

std::vector<InboundLedger::NeededHashT>
InboundLedger::getNeededHashes()
{
    std::vector<NeededHashT> ret;

    if (!haveHeader_)
    {
        ret.emplace_back(protocol::TMGetObjectByHash::otLEDGER, hash_);
        return ret;
    }

    if (!haveState_)
    {
        AccountStateSF filter(ledger_->stateMap().family().db(), app_.getLedgerMaster());
        for (auto const& h : neededStateHashes(4, &filter))
        {
            ret.emplace_back(protocol::TMGetObjectByHash::otSTATE_NODE, h);
        }
    }

    if (!haveTransactions_)
    {
        TransactionStateSF filter(ledger_->txMap().family().db(), app_.getLedgerMaster());
        for (auto const& h : neededTxHashes(4, &filter))
        {
            ret.emplace_back(protocol::TMGetObjectByHash::otTRANSACTION_NODE, h);
        }
    }

    return ret;
}

/**
 * Stash a TMLedgerData received from a peer for later processing
 * Returns 'true' if we need to dispatch
 */
bool
InboundLedger::gotData(
    std::weak_ptr<Peer> peer,
    std::shared_ptr<protocol::TMLedgerData> const& data)
{
    std::scoped_lock const sl(receivedDataLock_);

    if (isDone())
        return false;

    receivedData_.emplace_back(peer, data);

    if (receiveDispatched_)
        return false;

    receiveDispatched_ = true;
    return true;
}

/**
 * Process one TMLedgerData
 * Returns the number of useful nodes
 */
// VFALCO NOTE, it is not necessary to pass the entire Peer,
//              we can get away with just a resource::Consumer endpoint.
//
//        TODO Change peer to Consumer
//
int
InboundLedger::processData(std::shared_ptr<Peer> peer, protocol::TMLedgerData const& packet)
{
    if (packet.type() == protocol::liBASE)
    {
        if (packet.nodes().empty())
        {
            JLOG(journal_.warn()) << peer->id() << ": empty header data";
            peer->charge(resource::kFeeMalformedRequest, "ledger_data empty header");
            return -1;
        }

        SHAMapAddNode san;

        ScopedLockType const sl(mtx_);

        try
        {
            if (!haveHeader_)
            {
                if (!takeHeader(packet.nodes(0).nodedata()))
                {
                    JLOG(journal_.warn()) << "Got invalid header data";
                    peer->charge(resource::kFeeMalformedRequest, "ledger_data invalid header");
                    return -1;
                }

                // takeHeader() failed the acquisition. Nothing else signals that after isDone().
                if (failed_)
                {
                    done();
                    return 0;
                }

                san.incUseful();
            }

            if (!haveState_ && (packet.nodes().size() > 1) &&
                !takeAsRootNode(packet.nodes(1).nodedata(), san))
            {
                JLOG(journal_.warn()) << "Included AS root invalid for ledger " << hash_
                                      << " from peer " << peer->id();
                if (san.isInvalid())
                {
                    peer->charge(resource::kFeeInvalidData, "ledger_data invalid AS root");
                    return -1;
                }
            }

            if (!haveTransactions_ && (packet.nodes().size() > 2) &&
                !takeTxRootNode(packet.nodes(2).nodedata(), san))
            {
                JLOG(journal_.warn()) << "Included TX root invalid for ledger " << hash_
                                      << " from peer " << peer->id();
                if (san.isInvalid())
                {
                    peer->charge(resource::kFeeInvalidData, "ledger_data invalid TX root");
                    return -1;
                }
            }
        }
        catch (std::exception const& ex)
        {
            JLOG(journal_.warn()) << "Included AS/TX root invalid for ledger " << hash_
                                  << " from peer " << peer->id() << ": " << ex.what();
            using namespace std::string_literals;
            peer->charge(resource::kFeeInvalidData, "ledger_data "s + ex.what());
            return -1;
        }

        if (san.isUseful())
            progress_ = true;

        stats_ += san;
        return san.getGood();
    }

    if ((packet.type() == protocol::liTX_NODE) || (packet.type() == protocol::liAS_NODE))
    {
        if (packet.nodes().empty())
        {
            JLOG(journal_.info()) << peer->id() << ": response with no nodes";
            peer->charge(resource::kFeeMalformedRequest, "ledger_data no nodes");
            return -1;
        }

        ScopedLockType const sl(mtx_);

        SHAMapAddNode san;
        receiveNode(peer, packet, san);

        JLOG(journal_.debug()) << "Ledger "
                               << ((packet.type() == protocol::liTX_NODE) ? "TX" : "AS")
                               << " node stats: " << san.get();

        // `san` accumulates across the whole packet, so `isInvalid()` (bad_ > 0) does not mean the
        // packet had no useful nodes: credit whatever good/useful nodes were sent rather than
        // discarding everything because one node in an otherwise-good packet was bad.
        // Note: Peer charges for invalid/malformed data are issued from within receiveNode at the
        // exact failure site, so the peer is only charged for problems they are responsible for.
        if (san.isUseful())
            progress_ = true;

        stats_ += san;
        return san.getGood();
    }

    return -1;
}

namespace detail {
// Track the amount of useful data that each peer returns
struct PeerDataCounts
{
    // Map from peer to amount of useful the peer returned
    std::unordered_map<std::shared_ptr<Peer>, int> counts;
    // The largest amount of useful data that any peer returned
    int maxCount = 0;

    // Update the data count for a peer
    void
    update(std::shared_ptr<Peer>&& peer, int dataCount)
    {
        if (dataCount <= 0)
            return;
        maxCount = std::max(maxCount, dataCount);
        auto const i = counts.find(peer);
        if (i == counts.end())
        {
            counts.emplace(std::move(peer), dataCount);
            return;
        }
        i->second = std::max(i->second, dataCount);
    }

    // Prune all the peers that didn't return enough data.
    void
    prune()
    {
        // Remove all the peers that didn't return at least half as much data as
        // the best peer
        auto const thresh = maxCount / 2;
        auto i = counts.begin();
        while (i != counts.end())
        {
            if (i->second < thresh)
            {
                i = counts.erase(i);
            }
            else
            {
                ++i;
            }
        }
    }

    // call F with the `peer` parameter with a random sample of at most n values
    // of the counts vector.
    template <class F>
    void
    sampleN(std::size_t n, F&& f)
    {
        if (counts.empty())
            return;

        auto const outFunc = [&f](auto&& v) { f(v.first); };
        std::minstd_rand rng{std::random_device{}()};
#if _MSC_VER
        std::vector<std::pair<std::shared_ptr<Peer>, int>> s;
        s.reserve(n);
        std::sample(counts.begin(), counts.end(), std::back_inserter(s), n, rng);
        for (auto& v : s)
        {
            outFunc(v);
        }
#else
        std::sample(
            counts.begin(), counts.end(), boost::make_function_output_iterator(outFunc), n, rng);
#endif
    }
};
}  // namespace detail

/**
 * Process pending TMLedgerData
 * Query the a random sample of the 'best' peers
 */
void
InboundLedger::runData()
{
    // Maximum number of peers to request data from
    static constexpr std::size_t kMaxUsefulPeers = 6;

    decltype(receivedData_) data;

    // Reserve some memory so the first couple iterations don't reallocate
    data.reserve(8);

    detail::PeerDataCounts dataCounts;

    for (;;)
    {
        data.clear();

        {
            std::scoped_lock const sl(receivedDataLock_);

            if (receivedData_.empty())
            {
                receiveDispatched_ = false;
                break;
            }

            data.swap(receivedData_);
        }

        for (auto const& entry : data)
        {
            if (auto peer = entry.first.lock())
            {
                int const count = processData(peer, *entry.second);
                dataCounts.update(std::move(peer), count);
            }
        }
    }

    // Select a random sample of the peers that gives us the most nodes that are
    // useful
    dataCounts.prune();
    dataCounts.sampleN(kMaxUsefulPeers, [&](std::shared_ptr<Peer> const& peer) {
        trigger(peer, TriggerReason::Reply);
    });
}

json::Value
InboundLedger::getJson(int)
{
    json::Value ret(json::ValueType::Object);

    ScopedLockType const sl(mtx_);

    ret[jss::hash] = to_string(hash_);

    if (complete_)
        ret[jss::complete] = true;

    if (failed_)
        ret[jss::failed] = true;

    if (!complete_ && !failed_)
        ret[jss::peers] = static_cast<int>(peerSet_->getPeerIds().size());

    ret[jss::have_header] = haveHeader_;

    if (haveHeader_)
    {
        ret[jss::have_state] = haveState_;
        ret[jss::have_transactions] = haveTransactions_;
    }

    ret[jss::timeouts] = timeouts_;

    if (haveHeader_ && !haveState_)
    {
        json::Value hv(json::ValueType::Array);
        for (auto const& h : neededStateHashes(16, nullptr))
        {
            hv.append(to_string(h));
        }
        ret[jss::needed_state_hashes] = hv;
    }

    if (haveHeader_ && !haveTransactions_)
    {
        json::Value hv(json::ValueType::Array);
        for (auto const& h : neededTxHashes(16, nullptr))
        {
            hv.append(to_string(h));
        }
        ret[jss::needed_transaction_hashes] = hv;
    }

    return ret;
}

}  // namespace xrpl
