#include <xrpld/app/ledger/LedgerHistory.h>

#include <xrpld/app/ledger/LedgerPersistence.h>
#include <xrpld/app/ledger/LedgerToJson.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/insight/Collector.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/RippleLedgerHash.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/TxMeta.h>
#include <xrpl/shamap/SHAMapItem.h>
#include <xrpl/telemetry/MetricsRegistry.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl {

LedgerHistory::LedgerHistory(beast::insight::Collector::Ptr const& collector, Application& app)
    : app_(app)
    , collector_(collector)
    , mismatchCounter_(collector->makeCounter("ledger.history", "mismatch"))
    , consensusValidated_(
          "ConsensusValidated",
          64,
          std::chrono::minutes{5},
          stopwatch(),
          app_.getJournal("TaggedCache"))
    , j_(app.getJournal("LedgerHistory"))
{
    auto lockedMaps = ledgerMaps_.lock();
    lockedMaps->byHash = std::make_unique<LedgerMaps::LedgersByHash>(
        "LedgerCache",
        app_.config().getValueFor(SizedItem::LedgerSize),
        std::chrono::seconds{app_.config().getValueFor(SizedItem::LedgerAge)},
        stopwatch(),
        app_.getJournal("TaggedCache"));
}

bool
LedgerHistory::insert(std::shared_ptr<Ledger const> const& ledger, bool validated)
{
    if (!ledger->isImmutable())
        logicError("mutable Ledger in insert");

    XRPL_ASSERT(
        ledger->stateMap().getHash().isNonZero(), "xrpl::LedgerHistory::insert : nonzero hash");

    auto lockedMaps = ledgerMaps_.lock();
    bool const alreadyHad =
        lockedMaps->byHash->canonicalizeReplaceCache(ledger->header().hash, ledger);
    if (validated)
        lockedMaps->byIndex[ledger->header().seq] = ledger->header().hash;

    return alreadyHad;
}

LedgerHash
LedgerHistory::getLedgerHash(LedgerIndex index)
{
    auto lockedMaps = ledgerMaps_.lock();
    if (auto const it = lockedMaps->byIndex.find(index); it != lockedMaps->byIndex.end())
        return it->second;
    return {};
}

std::shared_ptr<Ledger const>
LedgerHistory::getLedgerBySeq(LedgerIndex index)
{
    UInt256 hash;
    {
        auto lockedMaps = ledgerMaps_.lock();
        if (auto const it = lockedMaps->byIndex.find(index); it != lockedMaps->byIndex.end())
            hash = it->second;
    }

    if (!hash.isZero())
        return getLedgerByHash(hash);

    Rules const rules{app_.config().features};
    Fees const fees = app_.config().fees.toFees();
    std::shared_ptr<Ledger const> ret = loadByIndex(index, rules, fees, app_);

    if (!ret)
        return ret;

    XRPL_ASSERT(
        ret->header().seq == index, "xrpl::LedgerHistory::getLedgerBySeq : result sequence match");

    {
        // Add this ledger to the local tracking by index
        auto lockedMaps = ledgerMaps_.lock();
        XRPL_ASSERT(
            ret->isImmutable(), "xrpl::LedgerHistory::getLedgerBySeq : immutable result ledger");
        lockedMaps->byHash->canonicalizeReplaceClient(ret->header().hash, ret);
        lockedMaps->byIndex[ret->header().seq] = ret->header().hash;
        return (ret->header().seq == index) ? ret : nullptr;
    }
}

std::shared_ptr<Ledger const>
LedgerHistory::getLedgerByHash(LedgerHash const& hash)
{
    std::shared_ptr<Ledger const> ret;
    {
        auto lockedMaps = ledgerMaps_.lock();
        ret = lockedMaps->byHash->fetch(hash);
    }

    if (ret)
    {
        XRPL_ASSERT(
            ret->isImmutable(),
            "xrpl::LedgerHistory::getLedgerByHash : immutable fetched "
            "ledger");
        XRPL_ASSERT(
            ret->header().hash == hash,
            "xrpl::LedgerHistory::getLedgerByHash : fetched ledger hash "
            "match");
        return ret;
    }

    Rules const rules{app_.config().features};
    Fees const fees = app_.config().fees.toFees();
    ret = loadByHash(hash, rules, fees, app_);

    if (!ret)
        return ret;

    XRPL_ASSERT(
        ret->isImmutable(), "xrpl::LedgerHistory::getLedgerByHash : immutable loaded ledger");
    XRPL_ASSERT(
        ret->header().hash == hash,
        "xrpl::LedgerHistory::getLedgerByHash : loaded ledger hash match");
    {
        auto lockedMaps = ledgerMaps_.lock();
        lockedMaps->byHash->canonicalizeReplaceClient(ret->header().hash, ret);
    }
    XRPL_ASSERT(
        ret->header().hash == hash, "xrpl::LedgerHistory::getLedgerByHash : result hash match");

    return ret;
}

namespace {

// Captures the sibling's contribution when builtLedger or validatedLedger
// detects a hash mismatch, so handleMismatch can run outside the cache lock.
struct MismatchInputs
{
    LedgerHash otherHash;
    std::optional<UInt256> otherConsensusHash;
    json::Value consensus;
};

}  // namespace

static void
logOne(ReadView const& ledger, UInt256 const& tx, char const* msg, beast::Journal const& j)
{
    auto const metaData = ledger.txRead(tx).second;

    if (metaData != nullptr)
    {
        JLOG(j.debug()) << "MISMATCH on TX " << tx << ": " << msg
                        << " is missing this transaction:\n"
                        << metaData->getJson(JsonOptions::Values::None);
    }
    else
    {
        JLOG(j.debug()) << "MISMATCH on TX " << tx << ": " << msg
                        << " is missing this transaction.";
    }
}

static void
logMetadataDifference(
    ReadView const& builtLedger,
    ReadView const& validLedger,
    UInt256 const& tx,
    beast::Journal j)
{
    auto const getMeta = [](ReadView const& ledger, UInt256 const& txID) {
        std::optional<TxMeta> ret;
        if (auto const meta = ledger.txRead(txID).second)
            ret.emplace(txID, ledger.seq(), *meta);
        return ret;
    };

    auto validMetaData = getMeta(validLedger, tx);
    auto builtMetaData = getMeta(builtLedger, tx);

    XRPL_ASSERT(
        validMetaData || builtMetaData, "xrpl::logMetadataDifference : some metadata present");

    if (validMetaData && builtMetaData)
    {
        auto const& validNodes = validMetaData->getNodes();
        auto const& builtNodes = builtMetaData->getNodes();

        bool const resultDiff = validMetaData->getResultTER() != builtMetaData->getResultTER();

        bool const indexDiff = validMetaData->getIndex() != builtMetaData->getIndex();

        bool const nodesDiff = validNodes != builtNodes;

        if (!resultDiff && !indexDiff && !nodesDiff)
        {
            JLOG(j.error()) << "MISMATCH on TX " << tx << ": No apparent mismatches detected!";
            return;
        }

        if (!nodesDiff)
        {
            if (resultDiff && indexDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different result and index!";
                JLOG(j.debug()) << " Built:"
                                << " Result: " << builtMetaData->getResult()
                                << " Index: " << builtMetaData->getIndex();
                JLOG(j.debug()) << " Valid:"
                                << " Result: " << validMetaData->getResult()
                                << " Index: " << validMetaData->getIndex();
            }
            else if (resultDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different result!";
                JLOG(j.debug()) << " Built:"
                                << " Result: " << builtMetaData->getResult();
                JLOG(j.debug()) << " Valid:"
                                << " Result: " << validMetaData->getResult();
            }
            else if (indexDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different index!";
                JLOG(j.debug()) << " Built:"
                                << " Index: " << builtMetaData->getIndex();
                JLOG(j.debug()) << " Valid:"
                                << " Index: " << validMetaData->getIndex();
            }
        }
        else
        {
            if (resultDiff && indexDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx
                                << ": Different result, index and nodes!";
                JLOG(j.debug()) << " Built:\n" << builtMetaData->getJson(JsonOptions::Values::None);
                JLOG(j.debug()) << " Valid:\n" << validMetaData->getJson(JsonOptions::Values::None);
            }
            else if (resultDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different result and nodes!";
                JLOG(j.debug()) << " Built:"
                                << " Result: " << builtMetaData->getResult() << " Nodes:\n"
                                << builtNodes.getJson(JsonOptions::Values::None);
                JLOG(j.debug()) << " Valid:"
                                << " Result: " << validMetaData->getResult() << " Nodes:\n"
                                << validNodes.getJson(JsonOptions::Values::None);
            }
            else if (indexDiff)
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different index and nodes!";
                JLOG(j.debug()) << " Built:"
                                << " Index: " << builtMetaData->getIndex() << " Nodes:\n"
                                << builtNodes.getJson(JsonOptions::Values::None);
                JLOG(j.debug()) << " Valid:"
                                << " Index: " << validMetaData->getIndex() << " Nodes:\n"
                                << validNodes.getJson(JsonOptions::Values::None);
            }
            else  // nodesDiff
            {
                JLOG(j.debug()) << "MISMATCH on TX " << tx << ": Different nodes!";
                JLOG(j.debug()) << " Built:"
                                << " Nodes:\n"
                                << builtNodes.getJson(JsonOptions::Values::None);
                JLOG(j.debug()) << " Valid:"
                                << " Nodes:\n"
                                << validNodes.getJson(JsonOptions::Values::None);
            }
        }

        return;
    }

    if (validMetaData)
    {
        JLOG(j.error()) << "MISMATCH on TX " << tx << ": Metadata Difference. Valid=\n"
                        << validMetaData->getJson(JsonOptions::Values::None);
    }

    if (builtMetaData)
    {
        JLOG(j.error()) << "MISMATCH on TX " << tx << ": Metadata Difference. Built=\n"
                        << builtMetaData->getJson(JsonOptions::Values::None);
    }
}

//------------------------------------------------------------------------------

// Return list of leaves sorted by key
static std::vector<SHAMapItem const*>
leaves(SHAMap const& sm)
{
    std::vector<SHAMapItem const*> v;
    for (auto const& item : sm)
        v.push_back(&item);
    std::ranges::sort(
        v, [](SHAMapItem const* lhs, SHAMapItem const* rhs) { return lhs->key() < rhs->key(); });
    return v;
}

void
LedgerHistory::handleMismatch(
    LedgerHash const& built,
    LedgerHash const& valid,
    std::optional<UInt256> const& builtConsensusHash,
    std::optional<UInt256> const& validatedConsensusHash,
    json::Value const& consensus)
{
    XRPL_ASSERT(built != valid, "xrpl::LedgerHistory::handleMismatch : unequal hashes");
    ++mismatchCounter_;

    auto const builtLedger = getLedgerByHash(built);
    auto const validLedger = getLedgerByHash(valid);

    // Records the classified mismatch reason as a labeled OTel counter so
    // fork diagnosis is a queryable time series, not just a log grep.
    auto const recordReason = [this](std::string_view reason) {
        if (auto* mr = app_.getMetricsRegistry())
            mr->incrementLedgerHistoryMismatch(reason);
    };

    if (!builtLedger || !validLedger)
    {
        JLOG(j_.error()) << "MISMATCH cannot be analyzed:"
                         << " builtLedger: " << to_string(built) << " -> " << builtLedger
                         << " validLedger: " << to_string(valid) << " -> " << validLedger;
        recordReason(telemetry::ledger_mismatch_reason::unknown);
        return;
    }

    XRPL_ASSERT(
        builtLedger->header().seq == validLedger->header().seq,
        "xrpl::LedgerHistory::handleMismatch : sequence match");

    if (auto const stream = j_.debug())
    {
        stream << "Built: " << getJson({*builtLedger, {}});
        stream << "Valid: " << getJson({*validLedger, {}});
        stream << "Consensus: " << consensus;
    }

    // Determine the mismatch reason, distinguishing Byzantine
    // failure from transaction processing difference

    // Disagreement over prior ledger indicates sync issue
    if (builtLedger->header().parentHash != validLedger->header().parentHash)
    {
        JLOG(j_.error()) << "MISMATCH on prior ledger";
        recordReason(telemetry::ledger_mismatch_reason::priorLedger);
        return;
    }

    // Disagreement over close time indicates Byzantine failure
    if (builtLedger->header().closeTime != validLedger->header().closeTime)
    {
        JLOG(j_.error()) << "MISMATCH on close time";
        recordReason(telemetry::ledger_mismatch_reason::closeTime);
        return;
    }

    // Tracks whether the mismatch reason has already been recorded. The
    // consensus tx-set hash disagreement is the root cause, so it is counted
    // once here; the tx-level comparison below still logs its diagnostics but
    // must not record a second reason for the same mismatch event.
    bool reasonRecorded = false;

    if (builtConsensusHash && validatedConsensusHash)
    {
        if (builtConsensusHash != validatedConsensusHash)
        {
            JLOG(j_.error()) << "MISMATCH on consensus transaction set "
                             << " built: " << to_string(*builtConsensusHash)
                             << " validated: " << to_string(*validatedConsensusHash);
            recordReason(telemetry::ledger_mismatch_reason::consensusTxset);
            reasonRecorded = true;
        }
        else
        {
            JLOG(j_.error()) << "MISMATCH with same consensus transaction set: "
                             << to_string(*builtConsensusHash);
        }
    }

    // Find differences between built and valid ledgers
    auto const builtTx = leaves(builtLedger->txMap());
    auto const validTx = leaves(validLedger->txMap());

    if (builtTx == validTx)
    {
        JLOG(j_.error()) << "MISMATCH with same " << builtTx.size() << " transactions";
        if (!reasonRecorded)
            recordReason(telemetry::ledger_mismatch_reason::sameTxsetDiffResult);
    }
    else
    {
        JLOG(j_.error()) << "MISMATCH with " << builtTx.size() << " built and " << validTx.size()
                         << " valid transactions.";
        if (!reasonRecorded)
            recordReason(telemetry::ledger_mismatch_reason::differentTxset);
    }

    JLOG(j_.error()) << "built\n" << getJson({*builtLedger, {}});
    JLOG(j_.error()) << "valid\n" << getJson({*validLedger, {}});

    // Log all differences between built and valid ledgers
    auto b = builtTx.begin();
    auto v = validTx.begin();
    while (b != builtTx.end() && v != validTx.end())
    {
        if ((*b)->key() < (*v)->key())
        {
            logOne(*builtLedger, (*b)->key(), "valid", j_);
            ++b;
        }
        else if ((*b)->key() > (*v)->key())
        {
            logOne(*validLedger, (*v)->key(), "built", j_);
            ++v;
        }
        else
        {
            if ((*b)->slice() != (*v)->slice())
            {
                // Same transaction with different metadata
                logMetadataDifference(*builtLedger, *validLedger, (*b)->key(), j_);
            }
            ++b;
            ++v;
        }
    }
    for (; b != builtTx.end(); ++b)
        logOne(*builtLedger, (*b)->key(), "valid", j_);
    for (; v != validTx.end(); ++v)
        logOne(*validLedger, (*v)->key(), "built", j_);
}

void
LedgerHistory::builtLedger(
    std::shared_ptr<Ledger const> const& ledger,
    UInt256 const& consensusHash,
    json::Value consensus)
{
    LedgerIndex const index = ledger->header().seq;
    LedgerHash const hash = ledger->header().hash;
    XRPL_ASSERT(!hash.isZero(), "xrpl::LedgerHistory::builtLedger : nonzero hash");

    std::optional<MismatchInputs> mismatch;

    consensusValidated_.fetchAndModify(index, [&](CvEntry& entry) {
        if (entry.validated && !entry.built)
        {
            SOMETIMES(
                entry.validated.value() != hash,
                "xrpl::LedgerHistory::builtLedger : validated-first mismatch");
            if (entry.validated.value() != hash)
            {
                JLOG(j_.error()) << "MISMATCH: seq=" << index
                                 << " validated:" << entry.validated.value() << " then:" << hash;
                mismatch = MismatchInputs{
                    .otherHash = entry.validated.value(),
                    .otherConsensusHash = entry.validatedConsensusHash,
                    .consensus = consensus,
                };
            }
            else
            {
                // We validated a ledger and then built it locally
                JLOG(j_.debug()) << "MATCH: seq=" << index << " late";
            }
        }

        entry.built.emplace(hash);
        entry.builtConsensusHash.emplace(consensusHash);
        entry.consensus.emplace(std::move(consensus));
    });

    if (mismatch)
    {
        handleMismatch(
            hash,
            mismatch->otherHash,
            consensusHash,
            mismatch->otherConsensusHash,
            mismatch->consensus);
    }
}

void
LedgerHistory::validatedLedger(
    std::shared_ptr<Ledger const> const& ledger,
    std::optional<UInt256> const& consensusHash)
{
    LedgerIndex const index = ledger->header().seq;
    LedgerHash const hash = ledger->header().hash;
    XRPL_ASSERT(!hash.isZero(), "xrpl::LedgerHistory::validatedLedger : nonzero hash");

    std::optional<MismatchInputs> mismatch;

    consensusValidated_.fetchAndModify(index, [&](CvEntry& entry) {
        if (entry.built && !entry.validated)
        {
            XRPL_ASSERT(
                entry.consensus.has_value(),
                "xrpl::LedgerHistory::validatedLedger : consensus set when built set");
            SOMETIMES(
                entry.built.value() != hash,
                "xrpl::LedgerHistory::validatedLedger : built-first mismatch");
            if (entry.built.value() != hash)
            {
                JLOG(j_.error()) << "MISMATCH: seq=" << index << " built:" << entry.built.value()
                                 << " then:" << hash;
                mismatch = MismatchInputs{
                    .otherHash = entry.built.value(),
                    .otherConsensusHash = entry.builtConsensusHash,
                    // NOLINTNEXTLINE(bugprone-unchecked-optional-access) set with built
                    .consensus = entry.consensus.value(),
                };
            }
            else
            {
                // We built a ledger locally and then validated it
                JLOG(j_.debug()) << "MATCH: seq=" << index;
            }
        }

        entry.validated.emplace(hash);
        entry.validatedConsensusHash = consensusHash;
    });

    if (mismatch)
    {
        handleMismatch(
            mismatch->otherHash,
            hash,
            mismatch->otherConsensusHash,
            consensusHash,
            mismatch->consensus);
    }
}

/**
 * Ensure byHash doesn't have the wrong hash for a particular index
 */
bool
LedgerHistory::fixIndex(LedgerIndex ledgerIndex, LedgerHash const& ledgerHash)
{
    auto lockedMaps = ledgerMaps_.lock();
    if (auto const it = lockedMaps->byIndex.find(ledgerIndex); it != lockedMaps->byIndex.end())
    {
        if (it->second != ledgerHash)
        {
            it->second = ledgerHash;
            return false;
        }
    }
    return true;
}

void
LedgerHistory::clearLedgerCachePrior(LedgerIndex seq)
{
    std::size_t hashesCleared = 0;
    std::size_t indexesCleared = 0;
    std::size_t cacheSize = 0;
    std::size_t indexSize = 0;

    // Snapshot the keys outside ledgerMaps_: getKeys() releases the cache
    // mutex around its allocation, and holding the outer lock across that
    // would block every other LedgerHistory call for the duration. byHash is
    // assigned once in the constructor and never reset (see sweep()).
    auto const* const byHash = [this] {
        auto lockedMaps = ledgerMaps_.lock();
        return lockedMaps->byHash.get();
    }();
    std::vector<LedgerHash> const keys = byHash->getKeys();

    for (LedgerHash const& it : keys)
    {
        auto const ledger = getLedgerByHash(it);
        if (!ledger || ledger->header().seq < seq)
        {
            auto lockedMaps = ledgerMaps_.lock();
            lockedMaps->byHash->del(it, false);
            ++hashesCleared;
        }
    }

    {
        auto lockedMaps = ledgerMaps_.lock();
        cacheSize = lockedMaps->byHash->size();

        auto& byIndex = lockedMaps->byIndex;
        std::size_t const sizeBefore = byIndex.size();
        byIndex.erase(byIndex.begin(), byIndex.lower_bound(seq));
        indexSize = byIndex.size();
        indexesCleared = sizeBefore - indexSize;

        ALWAYS(
            byIndex.empty() || byIndex.begin()->first >= seq,
            "xrpl::LedgerHistory::clearLedgerCachePrior : byIndex pruned to seq");
    }

    JLOG(j_.debug()) << "LedgersByHash: cleared " << hashesCleared << " entries before seq " << seq
                     << " (total now " << cacheSize << ")";

    JLOG(j_.debug()) << "LedgersByIndex: cleared " << indexesCleared << " index entries before seq "
                     << seq << " (total now " << indexSize << ")";
}

}  // namespace xrpl
