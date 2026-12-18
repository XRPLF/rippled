#pragma once

#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/Protocol.h>

#include <memory>
#include <set>
#include <string>

namespace xrpl {

class Application;
class CanonicalTXSet;
class Ledger;
class LedgerReplay;
class SHAMap;

/**
 * Build a new ledger by applying consensus transactions
 *
 * Build a new ledger by applying a set of transactions accepted as part of
 * consensus.
 *
 * @param parent The ledger to apply transactions to
 * @param closeTime The time the ledger closed
 * @param closeTimeCorrect Whether consensus agreed on close time
 * @param closeResolution Resolution used to determine consensus close time
 * @param app Handle to application instance
 * @param txs On entry, transactions to apply; on exit, transactions that must
 *            be retried in next round.
 * @param failedTxs Populated with transactions that failed in this round
 * @param j Journal to use for logging
 * @return The newly built ledger
 */
std::shared_ptr<Ledger>
buildLedger(
    std::shared_ptr<Ledger const> const& parent,
    NetClock::TimePoint closeTime,
    bool const closeTimeCorrect,
    NetClock::Duration closeResolution,
    Application& app,
    CanonicalTXSet& txns,
    std::set<TxID>& failedTxs,
    beast::Journal j);

/**
 * Build a new ledger by replaying transactions
 *
 * Build a new ledger by replaying transactions accepted into a prior ledger.
 *
 * @param replayData Data of the ledger to replay
 * @param applyFlags Flags to use when applying transactions
 * @param app Handle to application instance
 * @param j Journal to use for logging
 * @return The newly built ledger
 */
std::shared_ptr<Ledger>
buildLedger(
    LedgerReplay const& replayData,
    ApplyFlags applyFlags,
    Application& app,
    beast::Journal j);

/**
 * Classification of a single ledger transition verification attempt.
 */
enum class LedgerVerifyStatus {
    /** Deterministic replay reproduced candidate's exact header hash. */
    Valid,
    /** Transition violated header/tx/state rules; candidate should be quarantined. */
    Invalid,
    /** Local replay could not complete (e.g. missing SHAMap node); retry without quarantining. */
    Unavailable,
};

/**
 * Outcome of verifying a single ledger state transition.
 */
struct LedgerVerifyDetail
{
    /** Verification classification. */
    LedgerVerifyStatus status{LedgerVerifyStatus::Invalid};

    /** Diagnostic explanation populated when @ref status is not @ref LedgerVerifyStatus::Valid. */
    std::string reason;

    /** Convenience check for @ref LedgerVerifyStatus::Valid. */
    [[nodiscard]] bool
    ok() const
    {
        return status == LedgerVerifyStatus::Valid;
    }
};

/**
 * Cryptographically verify that @p candidate is a valid deterministic state
 * transition from @p parent.
 *
 * Validates header linkage, close-time invariants, and pseudo-transaction
 * placement, then replays @p candidate's transaction set in memory under full
 * consensus rules (@ref TapVerify, without flushing replay-generated dirty
 * nodes to NodeStore or mutating global server state) and compares the
 * resulting ledger header hash bit-for-bit.
 *
 * @param parent Verified immutable parent ledger.
 * @param candidate Immutable candidate ledger claiming @p parent as predecessor.
 * @param app Application instance providing rules and services.
 * @param j Journal for diagnostic logging.
 * @return Verification status and diagnostic reason, if not valid.
 */
LedgerVerifyDetail
verifyLedgerTransition(
    std::shared_ptr<Ledger const> const& parent,
    std::shared_ptr<Ledger const> const& candidate,
    Application& app,
    beast::Journal j);

}  // namespace xrpl
