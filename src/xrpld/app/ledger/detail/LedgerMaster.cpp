#include <xrpld/app/ledger/LedgerMaster.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/BuildLedger.h>
#include <xrpld/app/ledger/HeldTransactions.h>
#include <xrpld/app/ledger/InboundLedger.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/LedgerPersistence.h>
#include <xrpld/app/ledger/LedgerReplay.h>
#include <xrpld/app/ledger/LedgerReplayer.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/SHAMapStore.h>
#include <xrpld/app/misc/TxQ.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/rpc/detail/PathRequestManager.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/MathUtilities.h>
#include <xrpl/basics/RangeSet.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/UptimeClock.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/insight/Collector.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/AmendmentTable.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/LedgerTiming.h>
#include <xrpl/ledger/OrderBookDB.h>
#include <xrpl/ledger/PendingSaves.h>
#include <xrpl/ledger/View.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/rdb/RelationalDatabase.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <boost/icl/concept/interval_associator.hpp>
#include <boost/icl/concept/interval_set.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <sstream>
#include <utility>
#include <vector>

namespace xrpl {

/**
 * Don't catch up more than 100 ledgers (cannot exceed 256).
 *
 * A wider gap between the published and validated ledgers is abandoned rather
 * than filled, and publication jumps straight to the validated ledger. The 256
 * ceiling is how far back hashOfSeq() can reach in one skip-list lookup.
 */
static constexpr int kMaxLedgerGap{100};

/**
 * Don't acquire history if ledger is too old. Age of the validated ledger,
 * above which back-filling is skipped so the node can catch up first.
 */
static constexpr std::chrono::minutes kMaxLedgerAgeAcquire{1};

/**
 * Don't acquire history if write load is too high. The load is the number of
 * node objects queued or being written by the backend's batch writer; NuDB
 * always reports 0.
 */
static constexpr int kMaxWriteLoadAcquire{8192};

/**
 * Helper function for LedgerMaster::doAdvance()
 * Return true if candidateLedger should be fetched from the network.
 *
 * @param currentLedger Sequence of the newest validated ledger.
 * @param ledgerHistory How many ledgers of history the operator asked to keep.
 * @param minimumOnline Online-delete floor, or the oldest SQL ledger when
 * online delete is off; nullopt if unknown.
 * @param candidateLedger Sequence of the missing ledger being considered.
 * @param j Log sink for the decision.
 * @return true when the candidate may be the current ledger, falls inside the
 * configured history window, or is at or above the minimum to keep online.
 */
static bool
shouldAcquire(
    std::uint32_t const currentLedger,
    std::uint32_t const ledgerHistory,
    std::optional<LedgerIndex> const minimumOnline,
    std::uint32_t const candidateLedger,
    beast::Journal j)
{
    bool const ret = [&] {
        // Fetch ledger if it may be the current ledger
        if (candidateLedger >= currentLedger)
            return true;

        // Or if it is within our configured history range:
        if (currentLedger - candidateLedger <= ledgerHistory)
            return true;

        // Or if greater than or equal to a specific minimum ledger.
        // Do nothing if the minimum ledger to keep online is unknown.
        return minimumOnline.has_value() && candidateLedger >= *minimumOnline;
    }();

    JLOG(j.trace()) << "Missing ledger " << candidateLedger << (ret ? " should" : " should NOT")
                    << " be acquired";
    return ret;
}

LedgerMaster::LedgerMaster(
    Application& app,
    Stopwatch& stopwatch,
    beast::insight::Collector::Ptr const& collector,
    beast::Journal journal)
    : app_(app)
    , journal_(journal)
    , ledgerHistory_(collector, app)
    // A queued transaction is also held, so allow as many as the queue takes from one account.
    , heldTransactions_(setupTxQ(app_.config()).maximumTxnPerAccount)
    , standalone_(app_.config().standalone())
    , fetchDepth_(app_.getSHAMapStore().clampFetchDepth(app_.config().fetchDepth))
    , ledgerHistorySize_(app_.config().ledgerHistory)
    , ledgerFetchSize_(app_.config().getValueFor(SizedItem::LedgerFetch))
    , fetchPacks_(
          "FetchPack",
          65536,
          std::chrono::seconds{45},
          stopwatch,
          app_.getJournal("TaggedCache"))
    , stats_([this] { collectMetrics(); }, collector)
{
}

LedgerIndex
LedgerMaster::getCurrentLedgerIndex()
{
    return app_.getOpenLedger().current()->header().seq;
}

LedgerIndex
LedgerMaster::getValidLedgerIndex()
{
    return validLedgerSeq_;
}

bool
LedgerMaster::isCompatible(ReadView const& view, beast::Journal::Stream s, char const* reason)
{
    auto const validLedger = getValidatedLedger();

    if (validLedger && !areCompatible(*validLedger, view, s, reason))
    {
        return false;
    }

    {
        std::scoped_lock const sl(mutex_);

        if ((lastValidLedger_.second != 0) &&
            !areCompatible(lastValidLedger_.first, lastValidLedger_.second, view, s, reason))
        {
            return false;
        }
    }

    return true;
}

std::chrono::seconds
LedgerMaster::getPublishedLedgerAge()
{
    using namespace std::chrono_literals;
    std::chrono::seconds const pubClose{pubLedgerClose_.load()};
    if (pubClose == 0s)
    {
        JLOG(journal_.debug()) << "No published ledger";
        return Weeks{2};
    }

    std::chrono::seconds ret = app_.getTimeKeeper().closeTime().time_since_epoch();
    ret -= pubClose;
    ret = (ret > 0s) ? ret : 0s;
    static std::chrono::seconds kLastRet = -1s;

    if (ret != kLastRet)
    {
        JLOG(journal_.trace()) << "Published ledger age is " << ret.count();
        kLastRet = ret;
    }
    return ret;
}

std::chrono::seconds
LedgerMaster::getValidatedLedgerAge()
{
    using namespace std::chrono_literals;

    std::chrono::seconds const valClose{validLedgerSign_.load()};
    if (valClose == 0s)
    {
        JLOG(journal_.debug()) << "No validated ledger";
        return Weeks{2};
    }

    std::chrono::seconds ret = app_.getTimeKeeper().closeTime().time_since_epoch();
    ret -= valClose;
    ret = (ret > 0s) ? ret : 0s;
    static std::chrono::seconds kLastRet = -1s;

    if (ret != kLastRet)
    {
        JLOG(journal_.trace()) << "Validated ledger age is " << ret.count();
        kLastRet = ret;
    }
    return ret;
}

bool
LedgerMaster::isCaughtUp(std::string& reason)
{
    using namespace std::chrono_literals;

    if (getPublishedLedgerAge() > 3min)
    {
        reason = "No recently-published ledger";
        return false;
    }
    std::uint32_t const validClose = validLedgerSign_.load();
    std::uint32_t const pubClose = pubLedgerClose_.load();
    if ((validClose == 0u) || (pubClose == 0u))
    {
        reason = "No published ledger";
        return false;
    }
    if (validClose > (pubClose + 90))
    {
        reason = "Published ledger lags validated ledger";
        return false;
    }
    return true;
}

void
LedgerMaster::setValidLedger(std::shared_ptr<Ledger const> const& l)
{
    std::vector<NetClock::TimePoint> times;
    std::optional<UInt256> consensusHash;

    if (!standalone_)
    {
        auto validations = app_.getValidators().negativeUNLFilter(
            app_.getValidations().getTrustedForLedger(l->header().hash, l->header().seq));
        times.reserve(validations.size());
        for (auto const& val : validations)
            times.push_back(val->getSignTime());

        if (!validations.empty())
            consensusHash = validations.front()->getConsensusHash();
    }

    NetClock::TimePoint signTime;

    if (!times.empty() && times.size() >= app_.getValidators().quorum())
    {
        // Calculate the sample median
        std::ranges::sort(times);
        auto const t0 = times[(times.size() - 1) / 2];
        auto const t1 = times[times.size() / 2];
        signTime = t0 + (t1 - t0) / 2;
    }
    else
    {
        signTime = l->header().closeTime;
    }

    bool const wasColdStart = (validLedgerSeq_.load() == 0);
    validLedger_.set(l);
    validLedgerSign_ = signTime.time_since_epoch().count();
    XRPL_ASSERT(
        validLedgerSeq_ || !app_.getMaxDisallowedLedger() ||
            l->header().seq + maxLedgerDifference_ > app_.getMaxDisallowedLedger(),
        "xrpl::LedgerMaster::setValidLedger : valid ledger sequence");
    (void)maxLedgerDifference_;
    validLedgerSeq_ = l->header().seq;
    if (wasColdStart)
    {
        // Clear any pre-sync verification entries or pending walks before
        // anchoring on the first validated ledger.
        {
            std::scoped_lock const lock(verifyMutex_);
            verifiedLedgers_.clear();
            verifiedOrder_.clear();
            pendingByParent_.clear();
            pendingVerifyCount_ = 0;
            maxVerifiedSeq_.store(0);
            stepAcquireAt_.clear();
            lastVerifyProgress_ = std::chrono::steady_clock::now();
        }
        markLedgerVerified(l);
    }

    app_.getOPs().updateLocalTx(*l);
    app_.getSHAMapStore().onLedgerClosed(getValidatedLedger());
    ledgerHistory_.validatedLedger(l, consensusHash);
    app_.getAmendmentTable().doValidatedLedger(l);
    if (!app_.getOPs().isBlocked())
    {
        if (app_.getAmendmentTable().hasUnsupportedEnabled())
        {
            JLOG(journal_.error()) << "One or more unsupported amendments "
                                      "activated: server blocked.";
            app_.getOPs().setAmendmentBlocked();
        }
        else if (!app_.getOPs().isAmendmentWarned() || l->isFlagLedger())
        {
            // Amendments can lose majority, so re-check periodically (every
            // flag ledger), and clear the flag if appropriate. If an unknown
            // amendment gains majority log a warning as soon as it's
            // discovered, then again every flag ledger until the operator
            // upgrades, the amendment loses majority, or the amendment goes
            // live and the node gets blocked. Unlike being amendment blocked,
            // this message may be logged more than once per session, because
            // the node will otherwise function normally, and this gives
            // operators an opportunity to see and resolve the warning.
            if (auto const first = app_.getAmendmentTable().firstUnsupportedExpected())
            {
                JLOG(journal_.error()) << "One or more unsupported amendments "
                                          "reached majority. Upgrade before "
                                       << to_string(*first)
                                       << " to prevent your server from "
                                          "becoming amendment blocked.";
                app_.getOPs().setAmendmentWarned();
            }
            else
            {
                app_.getOPs().clearAmendmentWarned();
            }
        }
    }
}

void
LedgerMaster::setPubLedger(std::shared_ptr<Ledger const> const& l)
{
    pubLedger_ = l;
    pubLedgerClose_ = l->header().closeTime.time_since_epoch().count();
    pubLedgerSeq_ = l->header().seq;
}

bool
LedgerMaster::addHeldTransaction(
    SignerCheckedTx const& transaction,
    bool const local,
    ReadView const& openLedger)
{
    return heldTransactions_.tryInsert(transaction, local, openLedger);
}

std::size_t
LedgerMaster::getHeldTransactionCount() const
{
    return heldTransactions_.size();
}

// Validate a ledger's close time and sequence number if we're considering
// jumping to that ledger. This helps defend against some rare hostile or
// diverged majority scenarios.
bool
LedgerMaster::canBeCurrent(std::shared_ptr<Ledger const> const& ledger)
{
    XRPL_ASSERT(ledger, "xrpl::LedgerMaster::canBeCurrent : non-null input");

    if (auto const& header = ledger->header(); !isValidTimeResolution(header.closeTimeResolution))
    {
        JLOG(journal_.warn()) << "Candidate for current ledger has invalid close time resolution: "
                              << header.closeTimeResolution.count() << ", seq: " << header.seq;
        return false;
    }

    // Never jump to a candidate ledger that precedes our
    // last validated ledger

    auto const validLedger = getValidatedLedger();
    if (validLedger && (ledger->header().seq < validLedger->header().seq))
    {
        JLOG(journal_.trace()) << "Candidate for current ledger has low seq "
                               << ledger->header().seq << " < " << validLedger->header().seq;
        return false;
    }

    // Ensure this ledger's parent close time is within five minutes of
    // our current time. If we already have a known fully-valid ledger
    // we perform this check. Otherwise, we only do it if we've built a
    // few ledgers as our clock can be off when we first start up

    auto const closeTime = app_.getTimeKeeper().closeTime();
    auto const ledgerClose = ledger->header().parentCloseTime;

    using namespace std::chrono_literals;
    if ((validLedger || (ledger->header().seq > 10)) &&
        ((std::max(closeTime, ledgerClose) - std::min(closeTime, ledgerClose)) > 5min))
    {
        JLOG(journal_.warn()) << "Candidate for current ledger has close time "
                              << to_string(ledgerClose) << " at network time "
                              << to_string(closeTime) << " seq " << ledger->header().seq;
        return false;
    }

    if (validLedger)
    {
        // Sequence number must not be too high. We allow ten ledgers
        // for time inaccuracies plus a maximum run rate of one ledger
        // every two seconds. The goal is to prevent a malicious ledger
        // from increasing our sequence unreasonably high

        LedgerIndex maxSeq = validLedger->header().seq + 10;

        if (closeTime > validLedger->header().parentCloseTime)
        {
            maxSeq += std::chrono::duration_cast<std::chrono::seconds>(
                          closeTime - validLedger->header().parentCloseTime)
                          .count() /
                2;
        }

        if (ledger->header().seq > maxSeq)
        {
            JLOG(journal_.warn()) << "Candidate for current ledger has high seq "
                                  << ledger->header().seq << " > " << maxSeq;
            return false;
        }

        JLOG(journal_.trace()) << "Acceptable seq range: " << validLedger->header().seq
                               << " <= " << ledger->header().seq << " <= " << maxSeq;
    }

    return true;
}

void
LedgerMaster::switchLCL(std::shared_ptr<Ledger const> const& lastClosed)
{
    XRPL_ASSERT(lastClosed, "xrpl::LedgerMaster::switchLCL : non-null input");
    if (!lastClosed->isImmutable())
        logicError("mutable ledger in switchLCL");

    if (lastClosed->open())
        logicError("The new last closed ledger is open!");

    {
        std::scoped_lock const ml(mutex_);
        closedLedger_.set(lastClosed);
    }

    if (standalone_)
    {
        setFullLedger(lastClosed, true, false);
        tryAdvance();
    }
    else
    {
        checkAccept(lastClosed);
    }
}

bool
LedgerMaster::fixIndex(LedgerIndex ledgerIndex, LedgerHash const& ledgerHash)
{
    return ledgerHistory_.fixIndex(ledgerIndex, ledgerHash);
}

bool
LedgerMaster::storeLedger(std::shared_ptr<Ledger const> ledger)
{
    bool const validated = ledger->header().validated;
    // Returns true if we already had the ledger
    return ledgerHistory_.insert(ledger, validated);
}

void
LedgerMaster::pruneExpiredPendingLocked(std::chrono::steady_clock::time_point now)
{
    bool const progressStalled = (lastVerifyProgress_ == std::chrono::steady_clock::time_point{}) ||
        ((now - lastVerifyProgress_) >= kPendingVerifyTTL);

    for (auto it = pendingByParent_.begin(); it != pendingByParent_.end();)
    {
        auto& children = it->second.children;
        auto const oldSize = children.size();
        std::erase_if(children, [&](PendingVerifyEntry const& e) {
            auto const age = now - e.addedAt;
            return age >= kPendingVerifyMaxTTL || (progressStalled && age >= kPendingVerifyTTL);
        });
        pendingVerifyCount_ -= (oldSize - children.size());
        if (children.empty())
            it = pendingByParent_.erase(it);
        else
            ++it;
    }
}

void
LedgerMaster::requestOrScheduleVerify(LedgerHash const& hash, LedgerIndex seq)
{
    if (hash.isZero() || isLedgerInvalid(hash))
        return;

    // If InboundLedgers already holds this ledger as complete (e.g. an earlier
    // verification returned Unavailable or the ledger was evicted from
    // pendingByParent_), acquireAsync() would only refresh it without re-running
    // done(). Re-schedule verification directly on the already-complete ledger.
    if (auto const existing = app_.getInboundLedgers().find(hash);
        existing && existing->isComplete())
    {
        if (auto const existingLedger = existing->getLedger())
        {
            scheduleVerifyIfUnverified(existingLedger);
            return;
        }
    }

    app_.getJobQueue().addJob(JtAdvance, "AcqVerifyParent", [this, hash, seq] {
        app_.getInboundLedgers().acquireAsync(hash, seq, InboundLedger::Reason::GENERIC);
    });
}

void
LedgerMaster::sweepPendingVerify()
{
    if (standalone_)
        return;

    auto const now = std::chrono::steady_clock::now();
    std::vector<std::pair<LedgerHash, LedgerIndex>> toRetry;
    {
        std::scoped_lock const lock(verifyMutex_);
        pruneExpiredPendingLocked(now);
        for (auto& [parentHash, bucket] : pendingByParent_)
        {
            if (bucket.children.empty() || bucket.parentSeq == 0)
                continue;
            if (bucket.lastAcquireAt == std::chrono::steady_clock::time_point{} ||
                (now - bucket.lastAcquireAt) >= kPendingRetryInterval)
            {
                bucket.lastAcquireAt = now;
                toRetry.emplace_back(parentHash, bucket.parentSeq);
            }
        }
    }

    for (auto const& [parentHash, parentSeq] : toRetry)
    {
        if (auto const localParent = ledgerHistory_.getLedgerByHash(parentHash))
            scheduleVerifyIfUnverified(localParent);
        else
            requestOrScheduleVerify(parentHash, parentSeq);
    }
}

void
LedgerMaster::markLedgerVerified(std::shared_ptr<Ledger const> const& ledger, bool advanceTip)
{
    if (!ledger)
        return;

    auto const hash = ledger->header().hash;
    auto const seq = ledger->header().seq;
    auto const now = std::chrono::steady_clock::now();
    std::vector<std::shared_ptr<Ledger const>> readyChildren;
    {
        std::scoped_lock const lock(verifyMutex_);
        if (invalidLedgers_.contains(hash))
            return;
        lastVerifyProgress_ = now;
        if (verifiedLedgers_.insert(hash).second)
        {
            verifiedOrder_.push_back(hash);
            while (verifiedLedgers_.size() > kMaxVerifyCache && !verifiedOrder_.empty())
            {
                auto const oldest = verifiedOrder_.front();
                verifiedOrder_.pop_front();
                verifiedLedgers_.erase(oldest);
            }
            while (verifiedOrder_.size() > kMaxVerifyCache * 2)
            {
                auto const oldest = verifiedOrder_.front();
                verifiedOrder_.pop_front();
                if (verifiedLedgers_.size() > kMaxVerifyCache)
                    verifiedLedgers_.erase(oldest);
            }
        }
        if (advanceTip)
        {
            auto prevMax = maxVerifiedSeq_.load();
            while (seq > prevMax && !maxVerifiedSeq_.compare_exchange_weak(prevMax, seq))
            {
            }
        }
        stepAcquireAt_.erase(seq);

        if (auto it = pendingByParent_.find(hash); it != pendingByParent_.end())
        {
            pendingVerifyCount_ = (pendingVerifyCount_ >= it->second.children.size())
                ? (pendingVerifyCount_ - it->second.children.size())
                : 0;
            readyChildren.reserve(it->second.children.size());
            for (auto& entry : it->second.children)
                readyChildren.push_back(std::move(entry.ledger));
            pendingByParent_.erase(it);
        }
    }

    for (auto& child : readyChildren)
        scheduleVerifyIfUnverified(child);
}

void
LedgerMaster::markLedgerInvalid(LedgerHash const& hash, std::string const& reason)
{
    std::deque<LedgerHash> toPoison;
    toPoison.push_back(hash);
    bool addedRoot = false;
    std::vector<LedgerHash> addedDescendants;

    {
        std::scoped_lock const lock(verifyMutex_);
        while (!toPoison.empty())
        {
            auto const cur = toPoison.front();
            toPoison.pop_front();

            verifiedLedgers_.erase(cur);
            if (invalidLedgers_.insert(cur).second)
            {
                invalidOrder_.push_back(cur);
                if (invalidOrder_.size() > kMaxVerifyCache)
                {
                    invalidLedgers_.erase(invalidOrder_.front());
                    invalidOrder_.pop_front();
                }
                if (cur == hash)
                    addedRoot = true;
                else
                    addedDescendants.push_back(cur);
            }

            if (auto it = pendingByParent_.find(cur); it != pendingByParent_.end())
            {
                pendingVerifyCount_ = (pendingVerifyCount_ >= it->second.children.size())
                    ? (pendingVerifyCount_ - it->second.children.size())
                    : 0;
                for (auto const& entry : it->second.children)
                    toPoison.push_back(entry.ledger->header().hash);
                pendingByParent_.erase(it);
            }
        }
    }

    // Emit logs after releasing verifyMutex_ so a slow log sink cannot stall
    // consensus verification-cache lookups.
    if (addedRoot)
    {
        JLOG(journal_.error()) << "LEDGER_VERIFICATION_FAILED: quarantined invalid ledger " << hash
                               << " (" << reason << ")";
    }
    for (auto const& desc : addedDescendants)
    {
        JLOG(journal_.error()) << "LEDGER_VERIFICATION_FAILED: transitively quarantined descendant "
                               << desc << " of invalid ancestor " << hash;
    }
}

bool
LedgerMaster::isLedgerVerified(LedgerHash const& hash) const
{
    std::scoped_lock const lock(verifyMutex_);
    return verifiedLedgers_.contains(hash);
}

bool
LedgerMaster::isLedgerInvalid(LedgerHash const& hash) const
{
    std::scoped_lock const lock(verifyMutex_);
    return invalidLedgers_.contains(hash);
}

bool
LedgerMaster::isKnownValidatedHash(LedgerIndex seq, LedgerHash const& hash)
{
    auto const valSeq = validLedgerSeq_.load();
    if (valSeq == 0 || seq == 0 || seq > valSeq || hash.isZero())
        return false;

    try
    {
        auto expectedHash = getHashBySeq(seq);
        if (!expectedHash.isNonZero())
        {
            if (auto const walked = walkHashBySeq(seq, InboundLedger::Reason::GENERIC))
                expectedHash = *walked;
        }
        return expectedHash.isNonZero() && expectedHash == hash;
    }
    catch (std::exception const& ex)
    {
        JLOG(journal_.warn()) << "Unable to resolve validated hash for historical seq " << seq
                              << ": " << ex.what();
        return false;
    }
}

void
LedgerMaster::scheduleVerifyIfUnverified(std::shared_ptr<Ledger const> const& ledger)
{
    if (!ledger || !ledger->isImmutable() || standalone_)
        return;

    auto const hash = ledger->header().hash;
    {
        std::scoped_lock const lock(verifyMutex_);
        if (invalidLedgers_.contains(hash) || verifiedLedgers_.contains(hash))
            return;
        if (!inFlightVerify_.insert(hash).second)
            return;
    }

    bool const queued =
        app_.getJobQueue().addJob(JtLedgerData, "VerifyInbound", [this, l = ledger, hash] {
            struct Guard
            {
                LedgerMaster& lm;
                LedgerHash h;
                ~Guard()
                {
                    std::scoped_lock const lock(lm.verifyMutex_);
                    lm.inFlightVerify_.erase(h);
                }
            };
            bool verified = false;
            {
                Guard const guard{*this, hash};
                verified = verifyAndStoreInboundLedger(l);
            }
            if (verified)
            {
                checkAccept(l);
                tryAdvance();
            }
        });

    if (!queued)
    {
        std::scoped_lock const lock(verifyMutex_);
        inFlightVerify_.erase(hash);
    }
}

void
LedgerMaster::onInboundLedgerFailed(LedgerHash const& hash)
{
    auto const now = std::chrono::steady_clock::now();
    std::scoped_lock const lock(verifyMutex_);
    pruneExpiredPendingLocked(now);
    if (auto it = pendingByParent_.find(hash); it != pendingByParent_.end())
        it->second.lastAcquireAt = {};
}

bool
LedgerMaster::verifyAndStoreInboundLedger(std::shared_ptr<Ledger const> const& ledger)
{
    if (!ledger || !ledger->isImmutable())
        return false;

    auto const hash = ledger->header().hash;
    auto const parentHash = ledger->header().parentHash;
    auto const seq = ledger->header().seq;

    if (standalone_)
    {
        storeLedger(ledger);
        markLedgerVerified(ledger);
        return true;
    }

    if (isLedgerInvalid(hash))
        return false;

    if (isLedgerVerified(hash))
    {
        storeLedger(ledger);
        // Drain any children parked while this verified ledger was temporarily
        // absent from LedgerHistory.
        std::vector<std::shared_ptr<Ledger const>> readyChildren;
        {
            std::scoped_lock const lock(verifyMutex_);
            if (auto it = pendingByParent_.find(hash); it != pendingByParent_.end())
            {
                pendingVerifyCount_ = (pendingVerifyCount_ >= it->second.children.size())
                    ? (pendingVerifyCount_ - it->second.children.size())
                    : 0;
                readyChildren.reserve(it->second.children.size());
                for (auto& entry : it->second.children)
                    readyChildren.push_back(std::move(entry.ledger));
                pendingByParent_.erase(it);
            }
        }
        for (auto const& child : readyChildren)
            scheduleVerifyIfUnverified(child);
        return true;
    }

    // Prevent duplicate concurrent replays of the same hash across AcqDone,
    // AcqLocalVerify, and scheduleVerifyIfUnverified.
    {
        std::scoped_lock const lock(verifyMutex_);
        if (invalidLedgers_.contains(hash))
            return false;
        if (!activeVerify_.insert(hash).second)
            return false;
    }
    struct ActiveGuard
    {
        LedgerMaster& lm;
        LedgerHash h;
        ~ActiveGuard()
        {
            std::scoped_lock const lock(lm.verifyMutex_);
            lm.activeVerify_.erase(h);
        }
    };
    ActiveGuard const activeGuard{*this, hash};

    try
    {
        if (isLedgerInvalid(parentHash))
        {
            markLedgerInvalid(hash, "parent ledger " + to_string(parentHash) + " is invalid");
            return false;
        }

        // Historical ledgers at or below validLedgerSeq_ cannot advance
        // validation or consensus; preserve historical GENERIC fetches only
        // when the hash positively matches the validated chain.
        auto const valSeq = validLedgerSeq_.load();
        if (valSeq != 0 && seq <= valSeq)
        {
            if (isKnownValidatedHash(seq, hash))
            {
                storeLedger(ledger);
                return true;
            }
            return false;
        }

        auto verifyAgainstParent = [&](std::shared_ptr<Ledger const> const& p) -> bool {
            auto const res = verifyLedgerTransition(p, ledger, app_, journal_);
            switch (res.status)
            {
                case LedgerVerifyStatus::Valid:
                    storeLedger(ledger);
                    markLedgerVerified(ledger);
                    return true;
                case LedgerVerifyStatus::Invalid:
                    markLedgerInvalid(hash, res.reason);
                    return false;
                case LedgerVerifyStatus::Unavailable:
                    JLOG(journal_.warn()) << "Deferring verification of ledger " << seq << " ("
                                          << hash << "): " << res.reason;
                    return false;
            }
            return false;
        };

        auto const parent = ledgerHistory_.getLedgerByHash(parentHash);
        bool const parentVerified = isLedgerVerified(parentHash) ||
            (parent && parent->header().seq == 1 && getHashBySeq(1) == parentHash);

        if (parent && parentVerified)
            return verifyAgainstParent(parent);

        if (!parent && parentVerified)
        {
            if (auto const existing = app_.getInboundLedgers().find(parentHash);
                existing && existing->isComplete())
            {
                if (auto const existingParent = existing->getLedger())
                    return verifyAgainstParent(existingParent);
            }
        }

        // Cold-start bootstrap: before the node has any validated ledger anchor,
        // allow inbound ledgers into LedgerHistory so the node can establish its
        // first validated ledger (setValidLedger then clears and seeds
        // verifiedLedgers_).
        if (valSeq == 0 && !parent)
        {
            storeLedger(ledger);
            return true;
        }

        // Batched catch-up when further than kMaxVerifyWalk ledgers ahead of our
        // verified tip: use the candidate's skip list (hashOfSeq) to request an
        // intermediate stepping-stone ledger so we verify forward in bounded
        // batches without stalling after an extended disconnect.
        LedgerIndex const verifiedTip = std::max(valSeq, maxVerifiedSeq_.load());

        if (verifiedTip != 0 && seq > verifiedTip + kMaxVerifyWalk)
        {
            LedgerIndex stepSeq = verifiedTip + kMaxVerifyWalk;
            std::optional<LedgerHash> stepHash;
            try
            {
                if (seq - stepSeq <= 256)
                {
                    stepHash = hashOfSeq(*ledger, stepSeq, journal_);
                }
                else
                {
                    // For gaps > 256 ledgers, hashOfSeq can resolve any prior
                    // flag ledger (multiple of 256) stored in the candidate's
                    // long skip list, or step back by 256 ledgers at a time.
                    LedgerIndex const nextFlag = ((verifiedTip / 256) + 1) * 256;
                    if (nextFlag < seq)
                    {
                        stepSeq = nextFlag;
                        stepHash = hashOfSeq(*ledger, stepSeq, journal_);
                    }
                    if (!stepHash)
                    {
                        stepSeq = seq - 256;
                        stepHash = hashOfSeq(*ledger, stepSeq, journal_);
                    }
                }
            }
            catch (SHAMapMissingNode const& ex)
            {
                JLOG(journal_.warn()) << "Missing SHAMap node reading skip list of ledger " << seq
                                      << ": " << ex.what();
                return false;
            }

            if (stepHash && stepHash->isNonZero())
            {
                if (isLedgerInvalid(*stepHash))
                {
                    markLedgerInvalid(
                        hash,
                        "ancestor ledger " + std::to_string(stepSeq) + " (" + to_string(*stepHash) +
                            ") is invalid");
                    return false;
                }

                bool shouldAcquireStep = false;
                auto const now = std::chrono::steady_clock::now();
                {
                    std::scoped_lock const lock(verifyMutex_);
                    if (stepAcquireAt_.size() > 16)
                    {
                        for (auto it = stepAcquireAt_.begin(); it != stepAcquireAt_.end();)
                        {
                            if ((now - it->second) >= kPendingRetryInterval)
                                it = stepAcquireAt_.erase(it);
                            else
                                ++it;
                        }
                    }
                    auto const it = stepAcquireAt_.find(stepSeq);
                    if (it == stepAcquireAt_.end() || (now - it->second) >= kPendingRetryInterval)
                    {
                        stepAcquireAt_[stepSeq] = now;
                        shouldAcquireStep = true;
                    }
                }

                if (shouldAcquireStep)
                {
                    JLOG(journal_.info())
                        << "Batched verification catch-up: requesting intermediate ledger "
                        << stepSeq << " (" << *stepHash << ") between verified tip " << verifiedTip
                        << " and candidate " << seq;
                    requestOrScheduleVerify(*stepHash, stepSeq);
                }
            }
            return false;
        }

        // Multi-hop ancestor walk: park child until its parent is acquired and
        // verified. Recheck parent verified/invalid status under verifyMutex_
        // to close any race with concurrent markLedgerVerified() /
        // markLedgerInvalid().
        auto const now = std::chrono::steady_clock::now();
        bool needAcquireParent = false;
        bool parentBecameInvalid = false;
        bool parentBecameVerified = false;
        bool queueFull = false;
        {
            std::scoped_lock const lock(verifyMutex_);
            pruneExpiredPendingLocked(now);
            if (invalidLedgers_.contains(parentHash))
            {
                parentBecameInvalid = true;
            }
            else if (verifiedLedgers_.contains(parentHash))
            {
                parentBecameVerified = true;
            }
            else
            {
                auto it = pendingByParent_.find(parentHash);
                bool alreadyQueued = false;
                if (it != pendingByParent_.end())
                {
                    alreadyQueued =
                        std::ranges::any_of(it->second.children, [&](PendingVerifyEntry const& e) {
                            return e.ledger->header().hash == hash;
                        });
                }

                if (!alreadyQueued)
                {
                    if (pendingVerifyCount_ < kMaxPendingVerify)
                    {
                        if (it == pendingByParent_.end())
                        {
                            auto [inserted, _] = pendingByParent_.emplace(
                                parentHash, PendingParentBucket{{}, seq > 0 ? seq - 1 : 0, {}});
                            it = inserted;
                        }
                        if (it->second.parentSeq == 0 && seq > 0)
                            it->second.parentSeq = seq - 1;
                        it->second.children.push_back(PendingVerifyEntry{ledger, now});
                        ++pendingVerifyCount_;
                    }
                    else
                    {
                        queueFull = true;
                    }
                }

                if (it != pendingByParent_.end() && !it->second.children.empty())
                {
                    if (it->second.lastAcquireAt == std::chrono::steady_clock::time_point{} ||
                        (now - it->second.lastAcquireAt) >= kPendingRetryInterval)
                    {
                        it->second.lastAcquireAt = now;
                        needAcquireParent = true;
                    }
                }
                else if (queueFull)
                {
                    needAcquireParent = true;
                }
            }
        }

        if (queueFull)
        {
            JLOG(journal_.warn()) << "LedgerMaster: pending verification queue full ("
                                  << kMaxPendingVerify << "); continuing ancestor walk for ledger "
                                  << seq << " (" << hash << ")";
        }

        if (parentBecameInvalid)
        {
            markLedgerInvalid(hash, "parent ledger " + to_string(parentHash) + " became invalid");
            return false;
        }

        if (parentBecameVerified)
        {
            if (auto const readyParent = ledgerHistory_.getLedgerByHash(parentHash))
                return verifyAgainstParent(readyParent);
            if (auto const existing = app_.getInboundLedgers().find(parentHash);
                existing && existing->isComplete())
            {
                if (auto const existingParent = existing->getLedger())
                    return verifyAgainstParent(existingParent);
            }
            if (seq > 1)
            {
                {
                    std::scoped_lock const lock(verifyMutex_);
                    if (pendingVerifyCount_ < kMaxPendingVerify)
                    {
                        auto& bucket = pendingByParent_[parentHash];
                        bucket.parentSeq = seq - 1;
                        bool const dup =
                            std::ranges::any_of(bucket.children, [&](PendingVerifyEntry const& e) {
                                return e.ledger->header().hash == hash;
                            });
                        if (!dup)
                        {
                            bucket.children.push_back(PendingVerifyEntry{ledger, now});
                            ++pendingVerifyCount_;
                        }
                        bucket.lastAcquireAt = now;
                    }
                }
                app_.getJobQueue().addJob(
                    JtAdvance, "AcqVerifyParent", [this, parentHash, parentSeq = seq - 1] {
                        app_.getInboundLedgers().acquireAsync(
                            parentHash, parentSeq, InboundLedger::Reason::GENERIC);
                    });
            }
            return false;
        }

        if (parent)
        {
            scheduleVerifyIfUnverified(parent);
        }
        else if (needAcquireParent && seq > 1)
        {
            requestOrScheduleVerify(parentHash, seq - 1);
        }

        return false;
    }
    catch (std::exception const& ex)
    {
        JLOG(journal_.warn()) << "Exception while verifying inbound ledger " << seq << " (" << hash
                              << "): " << ex.what();
        return false;
    }
}

/**
 * Apply held transactions to the open ledger
 * This is normally called as we close the ledger.
 * The open ledger remains open to handle new transactions
 * until a new open ledger is built.
 */
void
LedgerMaster::applyHeldTransactions()
{
    // VFALCO NOTE The hash for an open ledger is undefined so we use
    // something that is a reasonable substitute.
    CanonicalTXSet const set =
        heldTransactions_.take(app_.getOpenLedger().current()->header().parentHash);

    if (!set.empty())
        app_.getOPs().processTransactionSet(set);
}

std::shared_ptr<STTx const>
LedgerMaster::popAcctTransaction(std::shared_ptr<STTx const> const& tx)
{
    return heldTransactions_.popAcctTransaction(tx);
}

void
LedgerMaster::setBuildingLedger(LedgerIndex i)
{
    buildingLedgerSeq_.store(i);
}

bool
LedgerMaster::haveLedger(std::uint32_t seq) const
{
    std::scoped_lock const sl(completeLock_);
    return boost::icl::contains(completeLedgers_, seq);
}

void
LedgerMaster::clearLedger(std::uint32_t seq)
{
    std::scoped_lock const sl(completeLock_);
    completeLedgers_.erase(seq);
}

bool
LedgerMaster::isValidated(ReadView const& ledger)
{
    if (ledger.open())
        return false;

    if (ledger.header().validated)
        return true;

    auto const seq = ledger.header().seq;
    try
    {
        // Use the skip list in the last validated ledger to see if ledger
        // comes before the last validated ledger (and thus has been
        // validated).
        auto const hash = walkHashBySeq(seq, InboundLedger::Reason::GENERIC);

        if (!hash || ledger.header().hash != *hash)
        {
            // This ledger's hash is not the hash of the validated ledger
            if (hash)
            {
                XRPL_ASSERT(hash->isNonZero(), "xrpl::LedgerMaster::isValidated : nonzero hash");
                UInt256 const valHash = app_.getRelationalDatabase().getHashByIndex(seq);
                if (valHash == ledger.header().hash)
                {
                    // SQL database doesn't match ledger chain
                    clearLedger(seq);
                }
            }
            return false;
        }
    }
    catch (SHAMapMissingNode const& mn)
    {
        JLOG(journal_.warn()) << "Ledger #" << seq << ": " << mn.what();
        return false;
    }

    // Mark ledger as validated to save time if we see it again.
    ledger.header().validated = true;
    return true;
}

// returns Ledgers we have all the nodes for
bool
LedgerMaster::getFullValidatedRange(std::uint32_t& minVal, std::uint32_t& maxVal)
{
    // Validated ledger is likely not stored in the DB yet so we use the
    // published ledger which is.
    maxVal = pubLedgerSeq_.load();

    if (maxVal == 0u)
        return false;

    std::optional<std::uint32_t> maybeMin;
    {
        std::scoped_lock const sl(completeLock_);
        maybeMin = prevMissing(completeLedgers_, maxVal);
    }

    if (maybeMin == std::nullopt)
    {
        minVal = maxVal;
    }
    else
    {
        minVal = 1 + *maybeMin;
    }

    return true;
}

// Returns Ledgers we have all the nodes for and are indexed
bool
LedgerMaster::getValidatedRange(std::uint32_t& minVal, std::uint32_t& maxVal)
{
    if (!getFullValidatedRange(minVal, maxVal))
        return false;

    // Remove from the validated range any ledger sequences that may not be
    // fully updated in the database yet

    auto const pendingSaves = app_.getPendingSaves().getSnapshot();

    if (!pendingSaves.empty() && ((minVal != 0) || (maxVal != 0)))
    {
        // Ensure we shrink the tips as much as possible. If we have 7-9 and
        // 8,9 are invalid, we don't want to see the 8 and shrink to just 9
        // because then we'll have nothing when we could have 7.
        while (pendingSaves.contains(maxVal))
            --maxVal;
        while (pendingSaves.contains(minVal))
            ++minVal;

        // Best effort for remaining exclusions
        for (auto const& v : pendingSaves)
        {
            if ((v.first >= minVal) && (v.first <= maxVal))
            {
                if (v.first > ((minVal + maxVal) / 2))
                {
                    maxVal = v.first - 1;
                }
                else
                {
                    minVal = v.first + 1;
                }
            }
        }

        if (minVal > maxVal)
            minVal = maxVal = 0;
    }

    return true;
}

// Get the earliest ledger we will let peers fetch
std::uint32_t
LedgerMaster::getEarliestFetch()
{
    // The earliest ledger we will let people fetch is ledger zero,
    // unless that creates a larger range than allowed
    std::uint32_t e = getClosedLedger()->header().seq;

    if (e > fetchDepth_)
    {
        e -= fetchDepth_;
    }
    else
    {
        e = 0;
    }
    return e;
}

void
LedgerMaster::tryFill(std::shared_ptr<Ledger const> ledger)
{
    std::uint32_t seq = ledger->header().seq;
    UInt256 prevHash = ledger->header().parentHash;

    std::map<std::uint32_t, LedgerHashPair> ledgerHashes;

    std::uint32_t minHas = seq;
    std::uint32_t maxHas = seq;

    node_store::Database& nodeStore{app_.getNodeStore()};
    while (!app_.getJobQueue().isStopping() && seq > 0)
    {
        {
            std::scoped_lock const ml(mutex_);
            minHas = seq;
            --seq;

            if (haveLedger(seq))
                break;
        }

        auto it(ledgerHashes.find(seq));

        if (it == ledgerHashes.end())
        {
            if (app_.isStopping())
                return;

            {
                std::scoped_lock const ml(completeLock_);
                completeLedgers_.insert(range(minHas, maxHas));
            }
            maxHas = minHas;
            ledgerHashes =
                app_.getRelationalDatabase().getHashesByIndex((seq < 500) ? 0 : (seq - 499), seq);
            it = ledgerHashes.find(seq);

            if (it == ledgerHashes.end())
                break;

            if (!nodeStore.fetchNodeObject(
                    ledgerHashes.begin()->second.ledgerHash, ledgerHashes.begin()->first))
            {
                // The ledger is not backed by the node store
                JLOG(journal_.warn())
                    << "SQL DB ledger sequence " << seq << " mismatches node store";
                break;
            }
        }

        if (it->second.ledgerHash != prevHash)
            break;

        prevHash = it->second.parentHash;
    }

    {
        std::scoped_lock const ml(completeLock_);
        completeLedgers_.insert(range(minHas, maxHas));
    }
    {
        std::scoped_lock const ml(mutex_);
        fillInProgress_ = 0;
        tryAdvance();
    }
}

/**
 * Request a fetch pack to get to the specified ledger
 */
void
LedgerMaster::getFetchPack(LedgerIndex missing, InboundLedger::Reason reason)
{
    LedgerIndex const ledgerIndex = missing + 1;

    auto const haveHash{getLedgerHashForHistory(ledgerIndex, reason)};
    if (!haveHash || haveHash->isZero())
    {
        JLOG(journal_.error()) << "No hash for fetch pack. Missing Index " << missing;
        return;
    }

    // Select target Peer based on highest score.  The score is randomized
    // but biased in favor of Peers with low latency.
    std::shared_ptr<Peer> target;
    {
        int maxScore = 0;
        auto const peerList = app_.getOverlay().getActivePeers();
        for (auto const& peer : peerList)
        {
            if (peer->hasRange(missing, missing + 1))
            {
                int const score = peer->getScore(true);
                if (!target || (score > maxScore))
                {
                    target = peer;
                    maxScore = score;
                }
            }
        }
    }

    if (target)
    {
        protocol::TMGetObjectByHash tmBH;
        tmBH.set_query(true);
        tmBH.set_type(protocol::TMGetObjectByHash::otFETCH_PACK);
        tmBH.set_ledgerhash(haveHash->begin(), 32);
        auto const packet = std::make_shared<Message>(tmBH, protocol::mtGET_OBJECTS);

        target->addObjectRequest({protocol::TMGetObjectByHash::otFETCH_PACK, *haveHash});
        target->send(packet);
        JLOG(journal_.trace()) << "Requested fetch pack for " << missing;
    }
    else
    {
        JLOG(journal_.debug()) << "No peer for fetch pack";
    }
}

void
LedgerMaster::fixMismatch(ReadView const& ledger)
{
    int invalidate = 0;
    std::optional<UInt256> hash;

    for (std::uint32_t lSeq = ledger.header().seq - 1; lSeq > 0; --lSeq)
    {
        if (haveLedger(lSeq))
        {
            try
            {
                hash = hashOfSeq(ledger, lSeq, journal_);
            }
            catch (std::exception const& ex)
            {
                JLOG(journal_.warn())
                    << "fixMismatch encounters partial ledger. Exception: " << ex.what();
                clearLedger(lSeq);
                return;
            }

            if (hash)
            {
                // try to close the seam
                auto const otherLedger = getLedgerBySeq(lSeq);

                if (otherLedger && (otherLedger->header().hash == *hash))
                {
                    // we closed the seam
                    if (invalidate != 0)
                    {
                        JLOG(journal_.warn()) << "Match at " << lSeq << ", " << invalidate
                                              << " prior ledgers invalidated";
                    }

                    return;
                }
            }

            clearLedger(lSeq);
            ++invalidate;
        }
    }

    // all prior ledgers invalidated
    if (invalidate != 0)
    {
        JLOG(journal_.warn()) << "All " << invalidate << " prior ledgers invalidated";
    }
}

void
LedgerMaster::setFullLedger(
    std::shared_ptr<Ledger const> const& ledger,
    bool isSynchronous,
    bool isCurrent)
{
    // A new ledger has been accepted as part of the trusted chain
    JLOG(journal_.debug()) << "Ledger " << ledger->header().seq
                           << " accepted :" << ledger->header().hash;
    XRPL_ASSERT(
        ledger->stateMap().getHash().isNonZero(),
        "xrpl::LedgerMaster::setFullLedger : nonzero ledger state hash");

    ledger->setValidated();
    ledger->setFull();

    if (isCurrent)
        ledgerHistory_.insert(ledger, true);

    {
        // Check the SQL database's entry for the sequence before this
        // ledger, if it's not this ledger's parent, invalidate it
        UInt256 const prevHash =
            app_.getRelationalDatabase().getHashByIndex(ledger->header().seq - 1);
        if (prevHash.isNonZero() && prevHash != ledger->header().parentHash)
            clearLedger(ledger->header().seq - 1);
    }

    pendSaveValidated(app_, ledger, isSynchronous, isCurrent);

    {
        std::scoped_lock const ml(completeLock_);
        completeLedgers_.insert(ledger->header().seq);
    }

    {
        std::scoped_lock const ml(mutex_);

        if (ledger->header().seq > validLedgerSeq_)
            setValidLedger(ledger);
        if (!pubLedger_)
        {
            setPubLedger(ledger);
            app_.getOrderBookDB().setup(ledger);
        }

        if (ledger->header().seq != 0 && haveLedger(ledger->header().seq - 1))
        {
            // we think we have the previous ledger, double check
            auto const prevLedger = getLedgerBySeq(ledger->header().seq - 1);

            if (!prevLedger || (prevLedger->header().hash != ledger->header().parentHash))
            {
                JLOG(journal_.warn()) << "Acquired ledger invalidates previous ledger: "
                                      << (prevLedger ? "hashMismatch" : "missingLedger");
                fixMismatch(*ledger);
            }
        }
    }
}

void
LedgerMaster::failedSave(std::uint32_t seq, UInt256 const& hash)
{
    clearLedger(seq);
    app_.getInboundLedgers().acquire(hash, seq, InboundLedger::Reason::GENERIC);
}

// Check if the specified ledger can become the new last fully-validated
// ledger.
void
LedgerMaster::checkAccept(UInt256 const& hash, std::uint32_t seq)
{
    if (!standalone_ && isLedgerInvalid(hash))
        return;

    std::size_t valCount = 0;

    if (seq != 0)
    {
        // Ledger is too old
        if (seq < validLedgerSeq_)
            return;

        auto const validations = app_.getValidators().negativeUNLFilter(
            app_.getValidations().getTrustedForLedger(hash, seq));
        valCount = validations.size();
        if (valCount >= app_.getValidators().quorum())
        {
            std::scoped_lock const ml(mutex_);
            if (seq > lastValidLedger_.second)
                lastValidLedger_ = std::make_pair(hash, seq);
        }

        if (seq == validLedgerSeq_)
            return;

        // Ledger could match the ledger we're already building
        if (seq == buildingLedgerSeq_)
            return;
    }

    auto ledger = ledgerHistory_.getLedgerByHash(hash);

    if (!ledger)
    {
        if (seq != 0 && getValidLedgerIndex() == 0 && valCount >= app_.getValidators().quorum())
        {
            // Set peers converged early if we can
            app_.getOverlay().checkTracking(seq);
        }

        // FIXME: We may not want to fetch a ledger with just one
        // trusted validation
        ledger = app_.getInboundLedgers().acquire(hash, seq, InboundLedger::Reason::GENERIC);
    }

    if (ledger)
        checkAccept(ledger);
}

/**
 * Determines how many validations are needed to fully validate a ledger
 *
 * @return Number of validations needed
 */
std::size_t
LedgerMaster::getNeededValidations()
{
    return standalone_ ? 0 : app_.getValidators().quorum();
}

void
LedgerMaster::checkAccept(std::shared_ptr<Ledger const> const& ledger)
{
    // Can we accept this ledger as our new last fully-validated ledger

    if (!canBeCurrent(ledger))
        return;

    if (!standalone_)
    {
        auto const h = ledger->header().hash;
        if (isLedgerInvalid(h))
        {
            JLOG(journal_.error())
                << "Refusing to accept invalid ledger " << ledger->header().seq << " (" << h << ")";
            return;
        }
        if (validLedgerSeq_.load() != 0 && !isLedgerVerified(h))
        {
            scheduleVerifyIfUnverified(ledger);
            return;
        }
    }

    // Can we advance the last fully-validated ledger? If so, can we
    // publish?
    std::unique_lock ml(mutex_);

    if (ledger->header().seq <= validLedgerSeq_)
        return;

    // Re-check verification under mutex_ to close the cold-start TOCTOU race
    // where a concurrent checkAccept() anchors validLedgerSeq_ between our
    // pre-lock check and acquiring mutex_.
    if (!standalone_)
    {
        auto const h = ledger->header().hash;
        if (isLedgerInvalid(h))
            return;
        if (validLedgerSeq_.load() != 0 && !isLedgerVerified(h))
        {
            ml.unlock();
            scheduleVerifyIfUnverified(ledger);
            return;
        }
    }

    auto const minVal = getNeededValidations();
    auto const validations = app_.getValidators().negativeUNLFilter(
        app_.getValidations().getTrustedForLedger(ledger->header().hash, ledger->header().seq));
    auto const tvc = validations.size();
    if (tvc < minVal)  // nothing we can do
    {
        JLOG(journal_.trace()) << "Only " << tvc << " validations for " << ledger->header().hash;
        return;
    }

    JLOG(journal_.info()) << "Advancing accepted ledger to " << ledger->header().seq
                          << " with >= " << minVal << " validations";

    ledger->setValidated();
    ledger->setFull();
    setValidLedger(ledger);
    if (!pubLedger_)
    {
        pendSaveValidated(app_, ledger, true, true);
        setPubLedger(ledger);
        app_.getOrderBookDB().setup(ledger);
    }

    std::uint32_t const base = app_.getFeeTrack().getLoadBase();
    auto fees = app_.getValidations().fees(ledger->header().hash, base);
    {
        auto fees2 = app_.getValidations().fees(ledger->header().parentHash, base);
        fees.reserve(fees.size() + fees2.size());
        std::ranges::copy(fees2, std::back_inserter(fees));
    }
    std::uint32_t fee = 0;
    if (!fees.empty())
    {
        std::ranges::sort(fees);
        if (auto const stream = journal_.debug())
        {
            std::stringstream s;
            s << "Received fees from validations: (" << fees.size() << ") ";
            for (auto const fee1 : fees)
            {
                s << " " << fee1;
            }
            stream << s.str();
        }
        fee = fees[fees.size() / 2];  // median
    }
    else
    {
        fee = base;
    }

    app_.getFeeTrack().setRemoteFee(fee);

    tryAdvance();

    if (ledger->seq() % 256 == 0)
    {
        // Check if the majority of validators run a higher version xrpld
        // software. If so print a warning.
        //
        // Validators include their xrpld software version in the validation
        // messages of every (flag - 1) ledger. We wait for one ledger time
        // before checking the version information to accumulate more validation
        // messages.

        auto const currentTime = app_.getTimeKeeper().now();
        bool needPrint = false;

        // The variable upgradeWarningPrevTime_ will be set when and only when
        // the warning is printed.
        if (upgradeWarningPrevTime_ == TimeKeeper::time_point())
        {
            // Have not printed the warning before, check if need to print.
            auto const vals = app_.getValidations().getTrustedForLedger(
                ledger->header().parentHash, ledger->header().seq - 1);
            std::size_t higherVersionCount = 0;
            std::size_t xrpldCount = 0;
            for (auto const& v : vals)
            {
                if (v->isFieldPresent(sfServerVersion))
                {
                    auto version = v->getFieldU64(sfServerVersion);
                    higherVersionCount += build_info::isNewerVersion(version) ? 1 : 0;
                    xrpldCount += build_info::isXrpldVersion(version) ? 1 : 0;
                }
            }
            // We report only if (1) we have accumulated validation messages
            // from 90% validators from the UNL, (2) 60% of validators
            // running the xrpld implementation have higher version numbers,
            // and (3) the calculation won't cause divide-by-zero.
            if (higherVersionCount > 0 && xrpldCount > 0)
            {
                static constexpr std::size_t kReportingPercent = 90;
                static constexpr std::size_t kCutoffPercent = 60;
                auto const unlSize{app_.getValidators().getQuorumKeys().second.size()};
                needPrint = unlSize > 0 &&
                    calculatePercent(vals.size(), unlSize) >= kReportingPercent &&
                    calculatePercent(higherVersionCount, xrpldCount) >= kCutoffPercent;
            }
        }
        // To throttle the warning messages, instead of printing a warning
        // every flag ledger, we print every week.
        else if (currentTime - upgradeWarningPrevTime_ >= Weeks{1})
        {
            // Printed the warning before, and assuming most validators
            // do not downgrade, we keep printing the warning
            // until the local server is restarted.
            needPrint = true;
        }

        if (needPrint)
        {
            upgradeWarningPrevTime_ = currentTime;
            auto const upgradeMsg =
                "Check for upgrade: "
                "A majority of trusted validators are "
                "running a newer version.";
            std::cerr << upgradeMsg << std::endl;
            JLOG(journal_.error()) << upgradeMsg;
        }
    }
}

/**
 * Report that the consensus process built a particular ledger
 */
void
LedgerMaster::consensusBuilt(
    std::shared_ptr<Ledger const> const& ledger,
    UInt256 const& consensusHash,
    json::Value consensus)
{
    // Because we just built a ledger, we are no longer building one
    setBuildingLedger(0);

    // No need to process validations in standalone mode
    if (standalone_)
        return;

    ledgerHistory_.builtLedger(ledger, consensusHash, std::move(consensus));

    if (ledger->header().seq <= validLedgerSeq_)
    {
        auto const stream = app_.getJournal("LedgerConsensus").info();
        JLOG(stream) << "Consensus built old ledger: " << ledger->header().seq
                     << " <= " << validLedgerSeq_;
        return;
    }

    // See if this ledger can be the new fully-validated ledger
    checkAccept(ledger);

    if (ledger->header().seq <= validLedgerSeq_)
    {
        auto const stream = app_.getJournal("LedgerConsensus").debug();
        JLOG(stream) << "Consensus ledger fully validated";
        return;
    }

    // This ledger cannot be the new fully-validated ledger, but
    // maybe we saved up validations for some other ledger that can be

    auto const validations =
        app_.getValidators().negativeUNLFilter(app_.getValidations().currentTrusted());

    /** @cond */
    /**
     * Track validation counts with sequence numbers.
     *
     * One tally per ledger hash, built while scanning the current trusted
     * validations. Every validation carries a sequence; the first nonzero one
     * seen for a hash is kept.
     *
     * @note Not thread-safe, and not intended to be: instances live only inside
     * this function.
     */
    class ValSeq
    {
    public:
        ValSeq() = default;

        /**
         * Counts one more validation for this ledger.
         *
         * @param seq Sequence the validation reported. Adopted only if no
         * sequence is known yet; zero leaves the tally's sequence unknown.
         */
        void
        mergeValidation(LedgerIndex seq)
        {
            valCount++;

            // If we didn't already know the sequence, now we do
            if (ledgerSeq == 0)
                ledgerSeq = seq;
        }

        /**
         * How many trusted validations named this ledger.
         */
        std::size_t valCount{0};

        /**
         * Sequence of this ledger, or 0 while still unknown.
         */
        LedgerIndex ledgerSeq{0};
    };
    /** @endcond */

    // Count the number of current, trusted validations
    HashMap<UInt256, ValSeq> count;
    for (auto const& v : validations)
    {
        ValSeq& vs = count[v->getLedgerHash()];
        vs.mergeValidation(v->getFieldU32(sfLedgerSequence));
    }

    auto const neededValidations = getNeededValidations();
    auto maxSeq = validLedgerSeq_.load();
    auto maxLedger = ledger->header().hash;

    // Of the ledgers with sufficient validations,
    // find the one with the highest sequence
    for (auto& v : count)
    {
        if (v.second.valCount > neededValidations)
        {
            // If we still don't know the sequence, get it
            if (v.second.ledgerSeq == 0)
            {
                if (auto const l = getLedgerByHash(v.first))
                    v.second.ledgerSeq = l->header().seq;
            }

            if (v.second.ledgerSeq > maxSeq)
            {
                maxSeq = v.second.ledgerSeq;
                maxLedger = v.first;
            }
        }
    }

    if (maxSeq > validLedgerSeq_)
    {
        auto const stream = app_.getJournal("LedgerConsensus").debug();
        JLOG(stream) << "Consensus triggered check of ledger";
        checkAccept(maxLedger, maxSeq);
    }
}

std::optional<LedgerHash>
LedgerMaster::getLedgerHashForHistory(LedgerIndex index, InboundLedger::Reason reason)
{
    // Try to get the hash of a ledger we need to fetch for history
    std::optional<LedgerHash> ret;
    auto const& l{histLedger_};

    if (l && l->header().seq >= index)
    {
        ret = hashOfSeq(*l, index, journal_);
        if (!ret)
            ret = walkHashBySeq(index, l, reason);
    }

    if (!ret)
        ret = walkHashBySeq(index, reason);

    return ret;
}

std::vector<std::shared_ptr<Ledger const>>
LedgerMaster::findNewLedgersToPublish(std::unique_lock<std::recursive_mutex>& sl)
{
    std::vector<std::shared_ptr<Ledger const>> ret;

    JLOG(journal_.trace()) << "findNewLedgersToPublish<";

    // No valid ledger, nothing to do
    if (validLedger_.empty())
    {
        JLOG(journal_.trace()) << "No valid journal, nothing to publish.";
        return {};
    }

    if (!pubLedger_)
    {
        JLOG(journal_.info()) << "First published ledger will be " << validLedgerSeq_;
        return {validLedger_.get()};
    }

    if (validLedgerSeq_ > (pubLedgerSeq_ + kMaxLedgerGap))
    {
        JLOG(journal_.warn()) << "Gap in validated ledger stream " << pubLedgerSeq_ << " - "
                              << validLedgerSeq_ - 1;

        auto const valLedger = validLedger_.get();
        ret.push_back(valLedger);
        setPubLedger(valLedger);
        app_.getOrderBookDB().setup(valLedger);

        return {valLedger};
    }

    if (validLedgerSeq_ <= pubLedgerSeq_)
    {
        JLOG(journal_.trace()) << "No valid journal, nothing to publish.";
        return {};
    }

    int acqCount = 0;

    auto pubSeq = pubLedgerSeq_ + 1;  // Next sequence to publish
    auto const valLedger = validLedger_.get();
    std::uint32_t const valSeq = valLedger->header().seq;

    ScopeUnlock const sul{sl};
    try
    {
        for (std::uint32_t seq = pubSeq; seq <= valSeq; ++seq)
        {
            JLOG(journal_.trace()) << "Trying to fetch/publish valid ledger " << seq;

            std::shared_ptr<Ledger const> ledger;
            // This can throw
            auto hash = hashOfSeq(*valLedger, seq, journal_);
            // VFALCO TODO Restructure this code so that zero is not
            // used.
            if (!hash)
                hash = beast::kZero;  // kludge
            if (seq == valSeq)
            {
                // We need to publish the ledger we just fully validated
                ledger = valLedger;
            }
            else if (hash->isZero())
            {
                // LCOV_EXCL_START
                JLOG(journal_.fatal()) << "Ledger: " << valSeq << " does not have hash for " << seq;
                UNREACHABLE(
                    "xrpl::LedgerMaster::findNewLedgersToPublish : ledger "
                    "not found");
                // LCOV_EXCL_STOP
            }
            else
            {
                ledger = ledgerHistory_.getLedgerByHash(*hash);
            }

            if (!app_.config().ledgerReplay)
            {
                // Can we try to acquire the ledger we need?
                if (!ledger && (++acqCount < ledgerFetchSize_))
                {
                    ledger = app_.getInboundLedgers().acquire(
                        *hash, seq, InboundLedger::Reason::GENERIC);
                }
            }

            // Did we acquire the next ledger we need to publish?
            if (ledger && (ledger->header().seq == pubSeq))
            {
                ledger->setValidated();
                ret.push_back(ledger);
                ++pubSeq;
            }
        }

        JLOG(journal_.trace()) << "ready to publish " << ret.size() << " ledgers.";
    }
    catch (std::exception const& ex)
    {
        JLOG(journal_.error()) << "Exception while trying to find ledgers to publish: "
                               << ex.what();
    }

    if (app_.config().ledgerReplay)
    {
        /* Narrow down the gap of ledgers, and try to replay them.
         * When replaying a ledger gap, if the local node has
         * the start ledger, it saves an expensive InboundLedger
         * acquire. If the local node has the finish ledger, it
         * saves a skip list acquire.
         */
        auto const& startLedger = ret.empty() ? pubLedger_ : ret.back();
        auto finishLedger = valLedger;
        while (startLedger->seq() + 1 < finishLedger->seq())
        {
            if (auto const parent =
                    ledgerHistory_.getLedgerByHash(finishLedger->header().parentHash);
                parent)
            {
                finishLedger = parent;
            }
            else
            {
                auto const numberLedgers = finishLedger->seq() - startLedger->seq() + 1;
                JLOG(journal_.debug())
                    << "Publish LedgerReplays " << numberLedgers
                    << " ledgers, from seq=" << startLedger->header().seq << ", "
                    << startLedger->header().hash << " to seq=" << finishLedger->header().seq
                    << ", " << finishLedger->header().hash;
                app_.getLedgerReplayer().replay(
                    InboundLedger::Reason::GENERIC, finishLedger->header().hash, numberLedgers);
                break;
            }
        }
    }

    return ret;
}

void
LedgerMaster::tryAdvance()
{
    std::scoped_lock const ml(mutex_);

    // Can't advance without at least one fully-valid ledger
    advanceWork_ = true;
    if (!advanceThread_ && !validLedger_.empty())
    {
        advanceThread_ = true;
        app_.getJobQueue().addJob(JtAdvance, "AdvanceLedger", [this] {
            std::unique_lock sl(mutex_);

            XRPL_ASSERT(
                !validLedger_.empty() && advanceThread_,
                "xrpl::LedgerMaster::tryAdvance : has valid ledger");

            JLOG(journal_.trace()) << "advanceThread<";

            try
            {
                doAdvance(sl);
            }
            catch (std::exception const& ex)
            {
                JLOG(journal_.fatal()) << "doAdvance throws: " << ex.what();
            }

            advanceThread_ = false;
            JLOG(journal_.trace()) << "advanceThread>";
            sl.unlock();
            sweepPendingVerify();
        });
    }
}

void
LedgerMaster::updatePaths()
{
    {
        std::scoped_lock const ml(mutex_);
        if (app_.getOPs().isNeedNetworkLedger())
        {
            --pathFindThread_;
            pathLedger_.reset();
            JLOG(journal_.debug()) << "Need network ledger for updating paths";
            return;
        }
    }

    while (!app_.getJobQueue().isStopping())
    {
        JLOG(journal_.debug()) << "updatePaths running";
        std::shared_ptr<ReadView const> lastLedger;
        {
            std::scoped_lock const ml(mutex_);

            if (!validLedger_.empty() &&
                (!pathLedger_ || (pathLedger_->header().seq != validLedgerSeq_)))
            {  // We have a new valid ledger since the last full pathfinding
                pathLedger_ = validLedger_.get();
                lastLedger = pathLedger_;
            }
            else if (pathFindNewRequest_)
            {  // We have a new request but no new ledger
                lastLedger = app_.getOpenLedger().current();
            }
            else
            {  // Nothing to do
                --pathFindThread_;
                pathLedger_.reset();
                JLOG(journal_.debug()) << "Nothing to do for updating paths";
                return;
            }
        }

        if (!standalone_)
        {  // don't pathfind with a ledger that's more than 60 seconds old
            using namespace std::chrono;
            auto const age = time_point_cast<seconds>(app_.getTimeKeeper().closeTime()) -
                lastLedger->header().closeTime;
            if (age > 1min)
            {
                JLOG(journal_.debug()) << "Published ledger too old for updating paths";
                std::scoped_lock const ml(mutex_);
                --pathFindThread_;
                pathLedger_.reset();
                return;
            }
        }

        try
        {
            auto& pathRequests = app_.getPathRequestManager();
            {
                std::scoped_lock const ml(mutex_);
                if (!pathRequests.requestsPending())
                {
                    --pathFindThread_;
                    pathLedger_.reset();
                    JLOG(journal_.debug()) << "No path requests found. Nothing to do for updating "
                                              "paths. "
                                           << pathFindThread_ << " jobs remaining";
                    return;
                }
            }
            JLOG(journal_.debug()) << "Updating paths";
            pathRequests.updateAll(lastLedger);

            std::scoped_lock const ml(mutex_);
            if (!pathRequests.requestsPending())
            {
                JLOG(journal_.debug()) << "No path requests left. No need for further updating "
                                          "paths";
                --pathFindThread_;
                pathLedger_.reset();
                return;
            }
        }
        catch (SHAMapMissingNode const& mn)
        {
            JLOG(journal_.info()) << "During pathfinding: " << mn.what();
            if (lastLedger->open())
            {
                // our parent is the problem
                app_.getInboundLedgers().acquire(
                    lastLedger->header().parentHash,
                    lastLedger->header().seq - 1,
                    InboundLedger::Reason::GENERIC);
            }
            else
            {
                // this ledger is the problem
                app_.getInboundLedgers().acquire(
                    lastLedger->header().hash,
                    lastLedger->header().seq,
                    InboundLedger::Reason::GENERIC);
            }
        }
    }
}

bool
LedgerMaster::newPathRequest()
{
    std::unique_lock ml(mutex_);
    pathFindNewRequest_ = newPFWork("PthFindNewReq", ml);
    return pathFindNewRequest_;
}

bool
LedgerMaster::isNewPathRequest()
{
    std::scoped_lock const ml(mutex_);
    bool const ret = pathFindNewRequest_;
    pathFindNewRequest_ = false;
    return ret;
}

// If the order book is radically updated, we need to reprocess all
// pathfinding requests.
bool
LedgerMaster::newOrderBookDB()
{
    // The books were rebuilt, so requests already serviced at the current
    // ledger must be recomputed.
    app_.getPathRequestManager().forceUpdateAll();

    std::unique_lock ml(mutex_);
    pathLedger_.reset();

    return newPFWork("PthFindOBDB", ml);
}

/**
 * A thread needs to be dispatched to handle pathfinding work of some kind.
 */
bool
LedgerMaster::newPFWork(char const* name, std::unique_lock<std::recursive_mutex>&)
{
    if (!app_.isStopping() && pathFindThread_ < 2 && app_.getPathRequestManager().requestsPending())
    {
        JLOG(journal_.debug()) << "newPFWork: Creating job. path find threads: " << pathFindThread_;
        if (app_.getJobQueue().addJob(JtUpdatePf, name, [this] { updatePaths(); }))
        {
            ++pathFindThread_;
        }
    }
    // If we're stopping don't give callers the expectation that their
    // request will be fulfilled, even if it may be serviced.
    return pathFindThread_ > 0 && !app_.isStopping();
}

std::recursive_mutex&
LedgerMaster::peekMutex()
{
    return mutex_;
}

// The current ledger is the ledger we believe new transactions should go in
std::shared_ptr<ReadView const>
LedgerMaster::getCurrentLedger()
{
    return app_.getOpenLedger().current();
}

std::shared_ptr<Ledger const>
LedgerMaster::getValidatedLedger()
{
    return validLedger_.get();
}

Rules
LedgerMaster::getValidatedRules()
{
    // Once we have a guarantee that there's always a last validated
    // ledger then we can dispense with the if.

    // Return the Rules from the last validated ledger.
    if (auto const ledger = getValidatedLedger())
        return ledger->rules();

    return Rules(app_.config().features);
}

// This is the last ledger we published to clients and can lag the validated
// ledger.
std::shared_ptr<ReadView const>
LedgerMaster::getPublishedLedger()
{
    std::scoped_lock const lock(mutex_);
    return pubLedger_;
}

std::string
LedgerMaster::getCompleteLedgers() const
{
    std::scoped_lock const sl(completeLock_);
    return to_string(completeLedgers_);
}

std::size_t
LedgerMaster::missingFromCompleteLedgerRange(LedgerIndex first, LedgerIndex last) const
{
    if (first > last)
    {
        // In expected usage, this will never happen because "first" is generally initialized to
        // "last", "last" is guaranteed to grow monotonically, and "first" either doesn't change
        // or grows more slowly.
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::LedgerMaster::missingFromCompleteLedgerRange : invalid parameters");
        return 0;
        // LCOV_EXCL_STOP
    }

    RangeSet<LedgerIndex> const target{range(first, last)};

    auto const missing = [&target, this] {
        std::scoped_lock const sl(completeLock_);
        return target - completeLedgers_;
    }();

    return boost::icl::size(missing);
}

std::optional<NetClock::TimePoint>
LedgerMaster::getCloseTimeBySeq(LedgerIndex ledgerIndex)
{
    UInt256 const hash = getHashBySeq(ledgerIndex);
    return hash.isNonZero() ? getCloseTimeByHash(hash, ledgerIndex) : std::nullopt;
}

std::optional<NetClock::TimePoint>
LedgerMaster::getCloseTimeByHash(LedgerHash const& ledgerHash, std::uint32_t index)
{
    auto const nodeObject = app_.getNodeStore().fetchNodeObject(ledgerHash, index);
    if (nodeObject && (nodeObject->getData().size() >= 120))
    {
        SerialIter it(nodeObject->getData().data(), nodeObject->getData().size());
        if (safeCast<HashPrefix>(it.get32()) == HashPrefix::LedgerMaster)
        {
            it.skip(
                4 + 8 + 32 +   // seq drops parentHash
                32 + 32 + 4);  // txHash acctHash parentClose
            return NetClock::TimePoint{NetClock::Duration{it.get32()}};
        }
    }

    return std::nullopt;
}

UInt256
LedgerMaster::getHashBySeq(std::uint32_t index)
{
    UInt256 hash = ledgerHistory_.getLedgerHash(index);

    if (hash.isNonZero())
        return hash;

    return app_.getRelationalDatabase().getHashByIndex(index);
}

std::optional<LedgerHash>
LedgerMaster::walkHashBySeq(std::uint32_t index, InboundLedger::Reason reason)
{
    std::optional<LedgerHash> ledgerHash;

    if (auto const referenceLedger = validLedger_.get())
        ledgerHash = walkHashBySeq(index, referenceLedger, reason);

    return ledgerHash;
}

std::optional<LedgerHash>
LedgerMaster::walkHashBySeq(
    std::uint32_t index,
    std::shared_ptr<ReadView const> const& referenceLedger,
    InboundLedger::Reason reason)
{
    if (!referenceLedger || (referenceLedger->header().seq < index))
    {
        // Nothing we can do. No validated ledger.
        return std::nullopt;
    }

    // See if the hash for the ledger we need is in the reference ledger
    auto ledgerHash = hashOfSeq(*referenceLedger, index, journal_);
    if (ledgerHash)
        return ledgerHash;

    // The hash is not in the reference ledger. Get another ledger which can
    // be located easily and should contain the hash.
    LedgerIndex const refIndex = getCandidateLedger(index);
    auto const refHash = hashOfSeq(*referenceLedger, refIndex, journal_);
    XRPL_ASSERT(refHash, "xrpl::LedgerMaster::walkHashBySeq : found ledger");
    if (refHash)
    {
        // Try the hash and sequence of a better reference ledger just found
        auto ledger = ledgerHistory_.getLedgerByHash(*refHash);

        if (ledger)
        {
            try
            {
                ledgerHash = hashOfSeq(*ledger, index, journal_);
            }
            catch (SHAMapMissingNode const&)
            {
                ledger.reset();
            }
        }

        // Try to acquire the complete ledger
        if (!ledger)
        {
            if (auto const l = app_.getInboundLedgers().acquire(*refHash, refIndex, reason))
            {
                ledgerHash = hashOfSeq(*l, index, journal_);
                XRPL_ASSERT(
                    ledgerHash,
                    "xrpl::LedgerMaster::walkHashBySeq : has complete "
                    "ledger");
            }
        }
    }
    return ledgerHash;
}

std::shared_ptr<Ledger const>
LedgerMaster::getLedgerBySeq(std::uint32_t index)
{
    if (index <= validLedgerSeq_)
    {
        // Always prefer a validated ledger
        if (auto valid = validLedger_.get())
        {
            if (valid->header().seq == index)
                return valid;

            try
            {
                auto const hash = hashOfSeq(*valid, index, journal_);

                if (hash)
                    return ledgerHistory_.getLedgerByHash(*hash);
            }
            catch (std::exception const&)  // NOLINT(bugprone-empty-catch)
            {
                // Missing nodes are already handled
            }
        }
    }

    if (auto ret = ledgerHistory_.getLedgerBySeq(index))
        return ret;

    auto ret = closedLedger_.get();
    if (ret && (ret->header().seq == index))
        return ret;

    clearLedger(index);
    return {};
}

std::shared_ptr<Ledger const>
LedgerMaster::getLedgerByHash(UInt256 const& hash)
{
    if (auto ret = ledgerHistory_.getLedgerByHash(hash))
        return ret;

    auto ret = closedLedger_.get();
    if (ret && (ret->header().hash == hash))
        return ret;

    return {};
}

void
LedgerMaster::setLedgerRangePresent(std::uint32_t minV, std::uint32_t maxV)
{
    std::scoped_lock const sl(completeLock_);
    completeLedgers_.insert(range(minV, maxV));
}

void
LedgerMaster::sweep()
{
    ledgerHistory_.sweep();
    fetchPacks_.sweep();
    sweepPendingVerify();
}

float
LedgerMaster::getCacheHitRate()
{
    return ledgerHistory_.getCacheHitRate();
}

void
LedgerMaster::clearPriorLedgers(LedgerIndex seq)
{
    std::scoped_lock const sl(completeLock_);
    if (seq > 0)
        completeLedgers_.erase(range(0u, seq - 1));
}

void
LedgerMaster::clearLedgerCachePrior(LedgerIndex seq)
{
    ledgerHistory_.clearLedgerCachePrior(seq);
}

void
LedgerMaster::takeReplay(std::unique_ptr<LedgerReplay> replay)
{
    replayData_ = std::move(replay);
}

std::unique_ptr<LedgerReplay>
LedgerMaster::releaseReplay()
{
    return std::move(replayData_);
}

void
LedgerMaster::fetchForHistory(
    std::uint32_t missing,
    bool& progress,
    InboundLedger::Reason reason,
    std::unique_lock<std::recursive_mutex>& sl)
{
    ScopeUnlock const sul{sl};
    if (auto hash = getLedgerHashForHistory(missing, reason))
    {
        XRPL_ASSERT(hash->isNonZero(), "xrpl::LedgerMaster::fetchForHistory : found ledger");
        auto ledger = getLedgerByHash(*hash);
        if (!ledger)
        {
            if (!app_.getInboundLedgers().isFailure(*hash))
            {
                ledger = app_.getInboundLedgers().acquire(*hash, missing, reason);
                if (!ledger && missing != fetchSeq_ &&
                    missing > app_.getNodeStore().earliestLedgerSeq())
                {
                    JLOG(journal_.trace()) << "fetchForHistory want fetch pack " << missing;
                    fetchSeq_ = missing;
                    getFetchPack(missing, reason);
                }
                else
                {
                    JLOG(journal_.trace()) << "fetchForHistory no fetch pack for " << missing;
                }
            }
            else
            {
                JLOG(journal_.debug()) << "fetchForHistory found failed acquire";
            }
        }
        if (ledger)
        {
            auto const seq = ledger->header().seq;
            XRPL_ASSERT(seq == missing, "xrpl::LedgerMaster::fetchForHistory : sequence match");
            JLOG(journal_.trace()) << "fetchForHistory acquired " << seq;
            setFullLedger(ledger, false, false);
            int fillInProgress = 0;
            {
                std::scoped_lock const lock(mutex_);
                histLedger_ = ledger;
                fillInProgress = fillInProgress_;
            }
            if (fillInProgress == 0 &&
                app_.getRelationalDatabase().getHashByIndex(seq - 1) == ledger->header().parentHash)
            {
                {
                    // Previous ledger is in DB
                    std::scoped_lock const lock(mutex_);
                    fillInProgress_ = seq;
                }
                app_.getJobQueue().addJob(
                    JtAdvance, "TryFill", [this, ledger] { tryFill(ledger); });
            }
            progress = true;
        }
        else
        {
            std::uint32_t fetchSz = 0;
            // Do not fetch ledger sequences lower
            // than the earliest ledger sequence
            fetchSz = app_.getNodeStore().earliestLedgerSeq();
            fetchSz = missing >= fetchSz ? std::min(ledgerFetchSize_, (missing - fetchSz) + 1) : 0;
            try
            {
                for (std::uint32_t i = 0; i < fetchSz; ++i)
                {
                    std::uint32_t const seq = missing - i;
                    if (auto h = getLedgerHashForHistory(seq, reason))
                    {
                        XRPL_ASSERT(
                            h->isNonZero(),
                            "xrpl::LedgerMaster::fetchForHistory : "
                            "prefetched ledger");
                        app_.getInboundLedgers().acquire(*h, seq, reason);
                    }
                }
            }
            catch (std::exception const& ex)
            {
                JLOG(journal_.warn()) << "Threw while prefetching: " << ex.what();
            }
        }
    }
    else
    {
        JLOG(journal_.fatal()) << "Can't find ledger following prevMissing " << missing;
        JLOG(journal_.fatal()) << "Pub:" << pubLedgerSeq_ << " Val:" << validLedgerSeq_;
        JLOG(journal_.fatal()) << "Ledgers: " << app_.getLedgerMaster().getCompleteLedgers();
        JLOG(journal_.fatal()) << "Acquire reason: "
                               << (reason == InboundLedger::Reason::HISTORY ? "HISTORY"
                                                                            : "NOT HISTORY");
        clearLedger(missing + 1);
        progress = true;
    }
}

// Try to publish ledgers, acquire missing ledgers
void
LedgerMaster::doAdvance(std::unique_lock<std::recursive_mutex>& sl)
{
    do
    {
        advanceWork_ = false;  // If there's work to do, we'll make progress
        bool progress = false;

        auto const pubLedgers = findNewLedgersToPublish(sl);
        if (pubLedgers.empty())
        {
            if (!standalone_ && !app_.getFeeTrack().isLoadedLocal() &&
                (app_.getJobQueue().getJobCount(JtPuboldledger) < 10) &&
                (validLedgerSeq_ == pubLedgerSeq_) &&
                (getValidatedLedgerAge() < kMaxLedgerAgeAcquire) &&
                (app_.getNodeStore().getWriteLoad() < kMaxWriteLoadAcquire))
            {
                // We are in sync, so can acquire
                InboundLedger::Reason const reason = InboundLedger::Reason::HISTORY;
                std::optional<std::uint32_t> missing;
                {
                    std::scoped_lock const sll(completeLock_);
                    missing = prevMissing(
                        completeLedgers_,
                        pubLedger_->header().seq,
                        app_.getNodeStore().earliestLedgerSeq());
                }
                if (missing)
                {
                    JLOG(journal_.trace()) << "tryAdvance discovered missing " << *missing;
                    if ((fillInProgress_ == 0 || *missing > fillInProgress_) &&
                        shouldAcquire(
                            validLedgerSeq_,
                            ledgerHistorySize_,
                            app_.getSHAMapStore().minimumOnline(),
                            *missing,
                            journal_))
                    {
                        JLOG(journal_.trace()) << "advanceThread should acquire";
                    }
                    else
                    {
                        missing = std::nullopt;
                    }
                }
                if (missing)
                {
                    fetchForHistory(*missing, progress, reason, sl);
                    if (validLedgerSeq_ != pubLedgerSeq_)
                    {
                        JLOG(journal_.debug()) << "tryAdvance found last valid changed";
                        progress = true;
                    }
                }
            }
            else
            {
                histLedger_.reset();
                JLOG(journal_.trace()) << "tryAdvance not fetching history";
            }
        }
        else
        {
            JLOG(journal_.trace())
                << "tryAdvance found " << pubLedgers.size() << " ledgers to publish";
            for (auto const& ledger : pubLedgers)
            {
                {
                    ScopeUnlock const sul{sl};
                    JLOG(journal_.debug()) << "tryAdvance publishing seq " << ledger->header().seq;
                    setFullLedger(ledger, true, true);
                }

                setPubLedger(ledger);

                {
                    ScopeUnlock const sul{sl};
                    app_.getOPs().pubLedger(ledger);
                }
            }

            app_.getOPs().clearNeedNetworkLedger();
            progress = newPFWork("PthFindNewLed", sl);
        }
        if (progress)
            advanceWork_ = true;
    } while (advanceWork_);
}

void
LedgerMaster::addFetchPack(UInt256 const& hash, Slice data)
{
    auto const bytes{data.size()};
    if (bytes > kFetchPackMaxNodeBytes)
    {
        JLOG(journal_.debug()) << "addFetchPack: node " << hash << " of " << bytes
                               << " bytes is too large to cache";
        return;
    }

    // A node already cached is kept, so a copy sent again is not reserved for or copied.
    if (fetchPacks_.touchIfExists(hash))
        return;

    // Reserve atomically, so nodes added at once cannot take the cache past its budget. A node
    // that does not fit is never copied.
    auto reserved{fetchPackBytes_.load()};
    do
    {
        if (reserved + bytes > kFetchPackCacheBytes)
        {
            JLOG(journal_.debug()) << "addFetchPack: cache full, node " << hash << " of " << bytes
                                   << " bytes not cached";
            return;
        }
    } while (!fetchPackBytes_.compare_exchange_weak(reserved, reserved + bytes));

    auto owned = std::unique_ptr<Blob>{};
    try
    {
        owned = std::make_unique<Blob>(data.begin(), data.end());
    }
    // Only an allocation failure lands here.
    // LCOV_EXCL_START
    catch (...)
    {
        fetchPackBytes_.fetch_sub(bytes);
        throw;
    }
    // LCOV_EXCL_STOP

    // The node's deleter returns its bytes, however the cache drops it. It frees the node first, so
    // the bytes reserved never fall below the node data held.
    auto const release = [counter = &fetchPackBytes_, bytes](Blob* blob) {
        std::default_delete<Blob>{}(blob);
        counter->fetch_sub(bytes);
    };
    auto node{std::shared_ptr<Blob>(owned.release(), release)};
    fetchPacks_.canonicalizeReplaceClient(hash, node);
}

std::optional<Blob>
LedgerMaster::getFetchPack(UInt256 const& hash)
{
    Blob data;
    if (fetchPacks_.retrieve(hash, data))
    {
        fetchPacks_.del(hash, false);
        if (hash == sha512Half(makeSlice(data)))
            return data;

        JLOG(journal_.debug()) << "getFetchPack: cached node " << hash
                               << " does not match its hash";
    }
    return std::nullopt;
}

void
LedgerMaster::gotFetchPack()
{
    if (!gotFetchPackThread_.test_and_set(std::memory_order_acquire))
    {
        app_.getJobQueue().addJob(JtLedgerData, "GotFetchPack", [&] {
            app_.getInboundLedgers().gotFetchPack();
            gotFetchPackThread_.clear(std::memory_order_release);
        });
    }
}

/**
 * Populate a fetch pack with data from the map the recipient wants.
 *
 * A recipient may or may not have the map that they are asking for. If
 * they do, we can optimize the transfer by not including parts of the
 * map that they are already have.
 *
 * @param have The map that the recipient already has (if any).
 * @param cnt The maximum number of nodes to return.
 * @param into The protocol object into which we add information.
 * @param seq The sequence number of the ledger the map is a part of.
 * @param withLeaves True if leaf nodes should be included.
 *
 * @note: The withLeaves parameter is configurable even though the
 *        code, so far, only ever sets the parameter to true.
 *
 *        The rationale is that for transaction trees, it may make
 *        sense to not include the leaves if the fetch pack is being
 *        constructed for someone attempting to get a recent ledger
 *        for which they already have the transactions.
 *
 *        However, for historical ledgers, which is the only use we
 *        have for fetch packs right now, it makes sense to include
 *        the transactions because the caller is unlikely to have
 *        them.
 */
static void
populateFetchPack(
    SHAMap const& want,
    SHAMap const* have,
    std::uint32_t cnt,
    protocol::TMGetObjectByHash* into,
    std::uint32_t seq,
    bool withLeaves = true)
{
    XRPL_ASSERT(cnt, "xrpl::populateFetchPack : nonzero count input");

    Serializer s(1024);

    want.visitDifferences(have, [&s, withLeaves, &cnt, into, seq](SHAMapTreeNode const& n) -> bool {
        if (!withLeaves && n.isLeaf())
            return true;

        s.erase();
        n.serializeWithPrefix(s);

        auto const& hash = n.getHash().asUInt256();

        protocol::TMIndexedObject* obj = into->add_objects();
        obj->set_ledgerseq(seq);
        obj->set_hash(hash.data(), hash.size());
        obj->set_data(s.getDataPtr(), s.getLength());

        return --cnt != 0;
    });
}

void
LedgerMaster::makeFetchPack(
    std::weak_ptr<Peer> const& wPeer,
    std::shared_ptr<protocol::TMGetObjectByHash> const& request,
    UInt256 haveLedgerHash,
    UptimeClock::TimePoint uptime)
{
    using namespace std::chrono_literals;
    if (UptimeClock::now() > uptime + 1s)
    {
        JLOG(journal_.info()) << "Fetch pack request got stale";
        return;
    }

    if (app_.getFeeTrack().isLoadedLocal() || (getValidatedLedgerAge() > 40s))
    {
        JLOG(journal_.info()) << "Too busy to make fetch pack";
        return;
    }

    auto const peer = wPeer.lock();

    if (!peer)
        return;

    auto have = getLedgerByHash(haveLedgerHash);

    if (!have)
    {
        JLOG(journal_.info()) << "Peer requests fetch pack for ledger we don't have: " << have;
        peer->charge(resource::kFeeRequestNoReply, "get_object ledger");
        return;
    }

    if (have->open())
    {
        JLOG(journal_.warn()) << "Peer requests fetch pack from open ledger: " << have;
        peer->charge(resource::kFeeMalformedRequest, "get_object ledger open");
        return;
    }

    if (have->header().seq < getEarliestFetch())
    {
        JLOG(journal_.debug()) << "Peer requests fetch pack that is too early";
        peer->charge(resource::kFeeMalformedRequest, "get_object ledger early");
        return;
    }

    auto want = getLedgerByHash(have->header().parentHash);

    if (!want)
    {
        JLOG(journal_.info()) << "Peer requests fetch pack for ledger whose predecessor we "
                              << "don't have: " << have;
        peer->charge(resource::kFeeRequestNoReply, "get_object ledger no parent");
        return;
    }

    try
    {
        Serializer hdr(128);

        protocol::TMGetObjectByHash reply;
        reply.set_query(false);

        reply.set_ledgerhash(request->ledgerhash());
        reply.set_type(protocol::TMGetObjectByHash::otFETCH_PACK);

        // Building a fetch pack:
        //  1. Add the header for the requested ledger.
        //  2. Add the nodes for the AccountStateMap of that ledger.
        //  3. If there are transactions, add the nodes for the
        //     transactions of the ledger.
        //  4. If the FetchPack now contains at least kFetchPackTargetObjects
        //     entries then stop.
        //  5. If not very much time has elapsed, then loop back and repeat
        //     the same process adding the previous ledger to the FetchPack.
        do
        {
            std::uint32_t const lSeq = want->header().seq;

            {
                // Serialize the ledger header:
                hdr.erase();

                hdr.add32(HashPrefix::LedgerMaster);
                addRaw(want->header(), hdr);

                // Add the data
                protocol::TMIndexedObject* obj = reply.add_objects();
                obj->set_hash(want->header().hash.data(), want->header().hash.size());
                obj->set_data(hdr.getDataPtr(), hdr.getLength());
                obj->set_ledgerseq(lSeq);
            }

            populateFetchPack(
                want->stateMap(), &have->stateMap(), kFetchPackStateNodes, &reply, lSeq);

            // We use nullptr here because transaction maps are per ledger
            // and so the requestor is unlikely to already have it.
            if (want->header().txHash.isNonZero())
                populateFetchPack(want->txMap(), nullptr, kFetchPackTxNodes, &reply, lSeq);

            if (reply.objects().size() >= kFetchPackTargetObjects)
                break;

            have = std::move(want);
            want = getLedgerByHash(have->header().parentHash);
        } while (want && UptimeClock::now() <= uptime + 1s);

        auto const msg = std::make_shared<Message>(reply, protocol::mtGET_OBJECTS);

        JLOG(journal_.info()) << "Built fetch pack with " << reply.objects().size() << " nodes ("
                              << msg->getBufferSize() << " bytes)";

        peer->send(msg);
    }
    catch (std::exception const& ex)
    {
        JLOG(journal_.warn()) << "Exception building fetch pack. Exception: " << ex.what();
    }
}

std::size_t
LedgerMaster::getFetchPackCacheSize() const
{
    return fetchPacks_.getCacheSize();
}

std::size_t
LedgerMaster::getFetchPackCacheBytes() const
{
    return fetchPackBytes_.load();
}

// Returns the minimum ledger sequence in SQL database, if any.
std::optional<LedgerIndex>
LedgerMaster::minSqlSeq()
{
    return app_.getRelationalDatabase().getMinLedgerSeq();
}

std::optional<UInt256>
LedgerMaster::txnIdFromIndex(uint32_t ledgerSeq, uint32_t txnIndex)
{
    uint32_t first = 0, last = 0;

    if (!getValidatedRange(first, last) || last < ledgerSeq)
        return {};

    auto const lgr = getLedgerBySeq(ledgerSeq);
    if (!lgr || lgr->txs.empty())
        return {};

    for (auto it = lgr->txs.begin(); it != lgr->txs.end(); ++it)
    {
        if (it->first && it->second && it->second->isFieldPresent(sfTransactionIndex) &&
            it->second->getFieldU32(sfTransactionIndex) == txnIndex)
            return it->first->getTransactionID();
    }

    return {};
}

}  // namespace xrpl
