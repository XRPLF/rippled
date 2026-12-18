#include <xrpld/app/ledger/BuildLedger.h>

#include <xrpld/app/ledger/LedgerReplay.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/AmendmentTable.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/BuildReadView.h>
#include <xrpl/ledger/CanonicalTXSet.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/LedgerTiming.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/entries/FeeSettingsEntry.h>
#include <xrpl/nodestore/NodeObject.h>
#include <xrpl/protocol/Indexes.h>  // IWYU pragma: keep
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SystemParameters.h>  // IWYU pragma: keep
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/tx/apply.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>

namespace xrpl {

/* Generic buildLedgerImpl that dispatches to ApplyTxs invocable with signature
    void(OpenView&, std::shared_ptr<Ledger> const&)
   It is responsible for adding transactions to the open view to generate the
   new ledger. It is generic since the mechanics differ for consensus
   generated ledgers versus replayed ledgers.
*/
template <class ApplyTxs>
std::shared_ptr<Ledger>
buildLedgerImpl(
    std::shared_ptr<Ledger const> const& parent,
    NetClock::TimePoint closeTime,
    bool const closeTimeCorrect,
    NetClock::Duration closeResolution,
    Application& app,
    beast::Journal j,
    ApplyTxs&& applyTxs,
    bool const flushDirty = true)
{
    auto built = std::make_shared<Ledger>(*parent, closeTime);

    if (built->isFlagLedger())
    {
        built->updateNegativeUNL();
    }

    // Set up to write SHAMap changes to our database,
    //   perform updates, extract changes

    {
        auto accum = [&] {
            auto const maxEntries = app.config().ledgerBuildEntryCacheMaxEntries.value_or(
                BuildReadView::kDefaultMaxEntries);
            if (maxEntries == 0)
                return OpenView(built.get());

            auto const cached = std::make_shared<BuildReadView const>(*built, maxEntries);
            return OpenView(cached.get(), cached);
        }();

        XRPL_ASSERT(!accum.open(), "xrpl::buildLedgerImpl : valid ledger state");
        applyTxs(accum, built);
        accum.apply(*built);
    }

    built->updateSkipList();
    if (flushDirty)
    {
        // Write the final version of all modified SHAMap
        // nodes to the node store to preserve the new LCL

        int const asf = built->stateMap().flushDirty(NodeObjectType::AccountNode);
        int const tmf = built->txMap().flushDirty(NodeObjectType::TransactionNode);
        JLOG(j.debug()) << "Flushed " << asf << " accounts and " << tmf << " transaction nodes";
    }
    built->unshare();

    // Accept ledger
    XRPL_ASSERT(
        built->header().seq < kXrpLedgerEarliestFees || FeeSettingsEntryR(*built),
        "xrpl::buildLedgerImpl : valid ledger fees");
    // The invariant: a ledger this function returns has both maps immutable, which is what
    // setAccepted() reports on (see Ledger::setImmutable()). Nothing downstream re-checks it.
    //
    // logicError() rather than UNREACHABLE(): the consensus caller acts on this ledger straight
    // away, so the stop has to name this site in every build rather than only where assertions
    // are on. See RCLConsensus::Adaptor::buildLCL().
    if (!built->setAccepted(closeTime, closeResolution, closeTimeCorrect))
    {
        // LCOV_EXCL_START
        logicError("buildLedgerImpl: accepted ledger map is invalid");
        // LCOV_EXCL_STOP
    }

    return built;
}

/**
 * Apply a set of consensus transactions to a ledger.
 *
 * @param app Handle to application
 * @param txns the set of transactions to apply,
 * @param failed set of transactions that failed to apply
 * @param view ledger to apply to
 * @param j Journal for logging
 * @return number of transactions applied; transactions to retry left in txns
 */

std::size_t
applyTransactions(
    Application& app,
    std::shared_ptr<Ledger const> const& built,
    CanonicalTXSet& txns,
    std::set<TxID>& failed,
    OpenView& view,
    beast::Journal j)
{
    bool certainRetry = true;
    std::size_t count = 0;

    // Attempt to apply all of the retriable transactions
    for (int pass = 0; pass < LEDGER_TOTAL_PASSES; ++pass)
    {
        JLOG(j.debug()) << (certainRetry ? "Pass: " : "Final pass: ") << pass << " begins ("
                        << txns.size() << " transactions)";
        int changes = 0;

        auto it = txns.begin();

        while (it != txns.end())
        {
            auto const txid = it->first.getTXID();

            try
            {
                if (pass == 0 && built->txExists(txid))
                {
                    it = txns.erase(it);
                    continue;
                }

                switch (applyTransaction(app, view, *it->second, certainRetry, TapNone, j))
                {
                    case ApplyTransactionResult::Success:
                        it = txns.erase(it);
                        ++changes;
                        break;

                    case ApplyTransactionResult::Fail:
                        failed.insert(txid);
                        it = txns.erase(it);
                        break;

                    case ApplyTransactionResult::Retry:
                        ++it;
                }
            }
            catch (std::exception const& ex)
            {
                JLOG(j.warn()) << "Transaction " << txid << " throws: " << ex.what();
                failed.insert(txid);
                it = txns.erase(it);
            }
        }

        JLOG(j.debug()) << (certainRetry ? "Pass: " : "Final pass: ") << pass << " completed ("
                        << changes << " changes)";

        // Accumulate changes.
        count += changes;

        // A non-retry pass made no changes
        if ((changes == 0) && !certainRetry)
            break;

        // Stop retriable passes
        if ((changes == 0) || (pass >= LEDGER_RETRY_PASSES))
            certainRetry = false;
    }

    // If there are any transactions left, we must have
    // tried them in at least one final pass
    XRPL_ASSERT(txns.empty() || !certainRetry, "xrpl::applyTransactions : retry transactions");
    return count;
}

// Build a ledger from consensus transactions
std::shared_ptr<Ledger>
buildLedger(
    std::shared_ptr<Ledger const> const& parent,
    NetClock::TimePoint closeTime,
    bool const closeTimeCorrect,
    NetClock::Duration closeResolution,
    Application& app,
    CanonicalTXSet& txns,
    std::set<TxID>& failedTxns,
    beast::Journal j)
{
    JLOG(j.debug()) << "Report: Transaction Set = " << txns.key() << ", close "
                    << closeTime.time_since_epoch().count()
                    << (closeTimeCorrect ? "" : " (incorrect)");

    return buildLedgerImpl(
        parent,
        closeTime,
        closeTimeCorrect,
        closeResolution,
        app,
        j,
        [&](OpenView& accum, std::shared_ptr<Ledger> const& built) {
            JLOG(j.debug()) << "Attempting to apply " << txns.size() << " transactions";

            auto const applied = applyTransactions(app, built, txns, failedTxns, accum, j);

            if (!txns.empty() || !failedTxns.empty())
            {
                JLOG(j.debug()) << "Applied " << applied << " transactions; " << failedTxns.size()
                                << " failed and " << txns.size() << " will be retried. "
                                << "Total transactions in ledger (including Inner Batch): "
                                << accum.txCount();
            }
            else
            {
                JLOG(j.debug()) << "Applied " << applied << " transactions. "
                                << "Total transactions in ledger (including Inner Batch): "
                                << accum.txCount();
            }
        });
}

// Build a ledger by replaying
std::shared_ptr<Ledger>
buildLedger(
    LedgerReplay const& replayData,
    ApplyFlags applyFlags,
    Application& app,
    beast::Journal j)
{
    auto const& replayLedger = replayData.replay();

    JLOG(j.debug()) << "Report: Replay Ledger " << replayLedger->header().hash;

    return buildLedgerImpl(
        replayData.parent(),
        replayLedger->header().closeTime,
        ((replayLedger->header().closeFlags & kSLcfNoConsensusTime) == 0),
        replayLedger->header().closeTimeResolution,
        app,
        j,
        [&](OpenView& accum, std::shared_ptr<Ledger> const& built) {
            for (auto& tx : replayData.orderedTxns())
            {
                // Inner batch transactions are applied as part of their outer
                // Batch transaction, never on their own. Skip them here so they
                // are not re-applied a second time outside of the batch during
                // replay.
                if (tx.second->isFlag(tfInnerBatchTxn))
                    continue;
                applyTransaction(app, accum, *tx.second, false, applyFlags, j);
            }
        });
}

LedgerVerifyDetail
verifyLedgerTransition(
    std::shared_ptr<Ledger const> const& parent,
    std::shared_ptr<Ledger const> const& candidate,
    Application& app,
    beast::Journal j)
{
    if (!parent || !candidate || !parent->isImmutable() || !candidate->isImmutable())
        return {LedgerVerifyStatus::Unavailable, "parent or candidate ledger is null or mutable"};

    if (!parent->stateMap().isValid() ||
        parent->stateMap().getHash().asUInt256() != parent->header().accountHash)
        return {LedgerVerifyStatus::Unavailable, "parent stateMap is unavailable or incomplete"};
    if (!candidate->txMap().isValid() ||
        candidate->txMap().getHash().asUInt256() != candidate->header().txHash)
        return {LedgerVerifyStatus::Unavailable, "candidate txMap is unavailable or incomplete"};

    auto const& ph = parent->header();
    auto const& ch = candidate->header();

    if (ch.seq != ph.seq + 1)
        return {LedgerVerifyStatus::Invalid, "sequence mismatch"};
    if (ch.parentHash != ph.hash)
        return {LedgerVerifyStatus::Invalid, "parentHash mismatch"};
    if (ch.parentCloseTime != ph.closeTime)
        return {LedgerVerifyStatus::Invalid, "parentCloseTime mismatch"};
    if (ch.closeTime <= ph.closeTime)
        return {LedgerVerifyStatus::Invalid, "closeTime does not advance past parentCloseTime"};
    if ((ch.closeFlags & ~kSLcfNoConsensusTime) != 0)
        return {LedgerVerifyStatus::Invalid, "unknown closeFlags bits set"};

    auto const expectedRes =
        getNextLedgerTimeResolution(ph.closeTimeResolution, getCloseAgree(ph), ch.seq);
    if (ch.closeTimeResolution != expectedRes)
        return {LedgerVerifyStatus::Invalid, "closeTimeResolution mismatch"};

    std::map<std::uint32_t, std::shared_ptr<STTx const>> orderedTxns;
    bool seenFee = false;
    std::unordered_set<UInt256> seenAmendments;
    std::shared_ptr<SLE const> parentAmendments;
    bool parentAmendmentsLoaded = false;

    try
    {
        for (auto const& item : candidate->txMap())
        {
            auto txPair = candidate->txRead(item.key());
            if (!txPair.first || !txPair.second ||
                !txPair.second->isFieldPresent(sfTransactionIndex))
                return {
                    LedgerVerifyStatus::Invalid,
                    "malformed transaction or metadata entry in txMap"};

            auto const txType = txPair.first->getTxnType();
            if ((txType == ttAMENDMENT || txType == ttFEE) && !parent->isFlagLedger())
                return {
                    LedgerVerifyStatus::Invalid,
                    "system pseudo-transaction outside post-flag ledger"};

            if (txType == ttFEE)
            {
                if (seenFee)
                    return {LedgerVerifyStatus::Invalid, "duplicate Fee pseudo-transaction"};
                seenFee = true;
            }
            else if (txType == ttAMENDMENT)
            {
                if (!txPair.first->isFieldPresent(sfAmendment))
                    return {
                        LedgerVerifyStatus::Invalid,
                        "EnableAmendment pseudo-transaction missing sfAmendment"};

                auto const amendment = txPair.first->getFieldH256(sfAmendment);
                if (!seenAmendments.insert(amendment).second)
                    return {
                        LedgerVerifyStatus::Invalid,
                        "duplicate EnableAmendment for same amendment in ledger"};

                // Enabling an amendment (no tfGotMajority/tfLostMajority flags)
                // requires a matured sfMajorities entry already recorded in the
                // parent ledger. This prevents a validator majority from
                // bypassing the amendment majority maturation period.
                if (!txPair.first->isFlag(tfGotMajority) && !txPair.first->isFlag(tfLostMajority))
                {
                    if (!parentAmendmentsLoaded)
                    {
                        parentAmendments = parent->read(keylet::amendments());
                        parentAmendmentsLoaded = true;
                    }
                    bool matured = false;
                    if (parentAmendments && parentAmendments->isFieldPresent(sfMajorities))
                    {
                        auto const reqTime = app.getAmendmentTable().getMajorityTime();
                        for (auto const& entry : parentAmendments->getFieldArray(sfMajorities))
                        {
                            if (entry.getFieldH256(sfAmendment) == amendment)
                            {
                                NetClock::TimePoint const majorityTime{
                                    NetClock::duration{entry[sfCloseTime]}};
                                if (majorityTime + reqTime <= ph.closeTime)
                                    matured = true;
                                break;
                            }
                        }
                    }
                    if (!matured)
                        return {
                            LedgerVerifyStatus::Invalid,
                            "enabling amendment without matured majority in parent ledger"};
                }
            }

            auto const txIndex = (*txPair.second)[sfTransactionIndex];
            if (!orderedTxns.emplace(txIndex, std::move(txPair.first)).second)
                return {LedgerVerifyStatus::Invalid, "duplicate sfTransactionIndex in txMap"};
        }
    }
    catch (SHAMapMissingNode const& ex)
    {
        return {
            LedgerVerifyStatus::Unavailable,
            std::string("missing SHAMap node reading candidate txMap: ") + ex.what()};
    }
    catch (std::exception const& ex)
    {
        // Local errors (e.g. std::bad_alloc, NodeStore backend failure, or an
        // unrecognized future transaction type on an older binary) must not
        // permanently quarantine a potentially honest ledger.
        return {
            LedgerVerifyStatus::Unavailable,
            std::string("unable to read candidate txMap entry: ") + ex.what()};
    }

    try
    {
        auto const rebuilt = buildLedgerImpl(
            parent,
            ch.closeTime,
            ((ch.closeFlags & kSLcfNoConsensusTime) == 0),
            ch.closeTimeResolution,
            app,
            j,
            [&](OpenView& accum, std::shared_ptr<Ledger> const&) {
                for (auto const& [idx, tx] : orderedTxns)
                {
                    if (tx->isFlag(tfInnerBatchTxn))
                        continue;
                    applyTransaction(app, accum, *tx, false, TapVerify, j);
                }
            },
            /*flushDirty=*/false);

        if (!rebuilt)
            return {LedgerVerifyStatus::Unavailable, "replay failed to construct ledger"};

        auto const& rh = rebuilt->header();
        if (rh.hash != ch.hash)
        {
            std::ostringstream oss;
            oss << "deterministic replay hash mismatch for seq=" << ch.seq
                << " expected_hash=" << rh.hash << " got_hash=" << ch.hash
                << " expected_acct=" << rh.accountHash << " got_acct=" << ch.accountHash
                << " expected_tx=" << rh.txHash << " got_tx=" << ch.txHash
                << " expected_drops=" << rh.drops.drops() << " got_drops=" << ch.drops.drops();
            return {LedgerVerifyStatus::Invalid, oss.str()};
        }
    }
    catch (SHAMapMissingNode const& ex)
    {
        return {
            LedgerVerifyStatus::Unavailable,
            std::string("missing SHAMap node during replay: ") + ex.what()};
    }
    catch (std::exception const& ex)
    {
        return {LedgerVerifyStatus::Unavailable, std::string("local replay error: ") + ex.what()};
    }

    return {LedgerVerifyStatus::Valid, {}};
}

}  // namespace xrpl
