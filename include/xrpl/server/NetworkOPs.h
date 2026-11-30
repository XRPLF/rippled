#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/server/InfoSub.h>

#include <boost/asio.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

namespace xrpl {

// Operations that clients may wish to perform against the network
// Master operational handler, server sequencer, network tracker

class Peer;
class STTx;
class ReadView;
class LedgerMaster;
class Transaction;
class ValidatorKeys;
class CanonicalTXSet;
class RCLCxPeerPos;
class SHAMap;

// This is the primary interface into the "client" portion of the program.
// Code that wants to do normal operations on the network such as
// creating and monitoring accounts, creating transactions, and so on
// should use this interface. The RPC code will primarily be a light wrapper
// over this code.
//
// Eventually, it will check the node's operating mode (synced, unsynced,
// etcetera) and defer to the correct means of processing. The current
// code assumes this node is synced (and will continue to do so until
// there's a functional network.
//

/**
 * Specifies the mode under which the server believes it's operating.
 *
 * This has implications about how the server processes transactions and
 * how it responds to requests (e.g. account balance request).
 *
 * @note Other code relies on the numerical values of these constants; do
 *       not change them without verifying each use and ensuring that it is
 *       not a breaking change.
 */
enum class OperatingMode {
    DISCONNECTED = 0,  ///< not ready to process requests
    CONNECTED = 1,     ///< convinced we are talking to the network
    SYNCING = 2,       ///< fallen slightly behind
    TRACKING = 3,      ///< convinced we agree with the network
    FULL = 4,          ///< we have the ledger and can even validate
};

/**
 * Provides server functionality for clients.
 *
 * Clients include backend applications, local commands, and connected
 * clients. This class acts as a proxy, fulfilling the command with local
 * data if possible, or asking the network and returning the results if
 * needed.
 *
 * A backend application or local client can trust a local instance of
 * xrpld / NetworkOPs. However, client software connecting to non-local
 * instances of xrpld will need to be hardened to protect against hostile
 * or unreliable servers.
 */
class NetworkOPs : public InfoSub::Source
{
public:
    using ClockType = beast::AbstractClock<std::chrono::steady_clock>;

    enum class FailHard : unsigned char { No, Yes };

    /**
     * Converts a boolean to a FailHard value.
     *
     * @param noMeansDont Whether the submission has the `fail_hard` setting.
     * @return FailHard::Yes if @p noMeansDont is true, FailHard::No if not.
     */
    static FailHard
    doFailHard(bool noMeansDont)
    {
        return noMeansDont ? FailHard::Yes : FailHard::No;
    }

public:
    ~NetworkOPs() override = default;

    /**
     * Cancels the timers of this object and waits until their pending
     * handlers are done.
     */
    virtual void
    stop() = 0;

    //--------------------------------------------------------------------------
    //
    // Network information
    //

    /**
     * Returns the operating mode of the server.
     *
     * @return The mode.
     */
    [[nodiscard]] virtual OperatingMode
    getOperatingMode() const = 0;

    /**
     * Returns the name of an operating mode.
     *
     * @param mode The mode to name.
     * @param admin If true and @p mode is OperatingMode::FULL, the name is
     *        `proposing` or `validating` when the state of consensus is
     *        that.
     * @return `disconnected`, `connected`, `syncing`, `tracking` or `full`,
     *         or one of the two names that @p admin permits.
     */
    [[nodiscard]] virtual std::string
    strOperatingMode(OperatingMode const mode, bool const admin = false) const = 0;

    /**
     * Returns the name of the operating mode of the server.
     *
     * @param admin If true and the mode is OperatingMode::FULL, the name is
     *        `proposing` or `validating` when the state of consensus is
     *        that.
     * @return `disconnected`, `connected`, `syncing`, `tracking` or `full`,
     *         or one of the two names that @p admin permits.
     */
    [[nodiscard]] virtual std::string
    strOperatingMode(bool const admin = false) const = 0;

    //--------------------------------------------------------------------------
    //
    // Transaction processing
    //

    /**
     * Checks a transaction and schedules a job that processes it. The
     * function must complete immediately: it does not wait for the job.
     *
     * The function drops the transaction, and gives no result to the caller,
     * when the server needs a ledger from the network, when the transaction
     * has the flag `tfInnerBatchTxn`, when the hash router has it marked as
     * bad, or when it is not valid. The job calls processTransaction for a
     * transaction that is not local, from a connection that is not
     * privileged, with FailHard::No.
     *
     * @param iTrans The transaction to submit.
     */
    virtual void
    submitTransaction(std::shared_ptr<STTx const> const&) = 0;

    /**
     * Process transactions as they arrive from the network or which are
     * submitted by clients. Process local transactions synchronously
     *
     * @param transaction Transaction object
     * @param bUnlimited True when the transaction gets the flag TapUnlimited:
     *        a privileged client connection submitted it, or a peer in the
     *        cluster of this server sent it and did not mark it as deferred.
     * @param bLocal Client submission.
     * @param failType fail_hard setting from transaction submission.
     */
    virtual void
    processTransaction(
        std::shared_ptr<Transaction>& transaction,
        bool bUnlimited,
        bool bLocal,
        FailHard failType) = 0;

    /**
     * Process a set of transactions synchronously, and ensuring that they are
     * processed in one batch.
     *
     * @param set Transaction object set
     */
    virtual void
    processTransactionSet(CanonicalTXSet const& set) = 0;

    //--------------------------------------------------------------------------
    //
    // Owner functions
    //

    /**
     * Returns the offers and the trust lines in the owner directory of an
     * account.
     *
     * @param lpLedger The ledger to read. It must not be null.
     * @param account The account.
     * @return An object. `offers` has the offers and `ripple_lines` has the
     *         trust lines. A member is there only when the account has one
     *         entry or more of that type.
     *
     * @note The function fails an assertion for an entry of the owner
     *       directory that is not an offer and not a trust line.
     */
    virtual json::Value
    getOwnerInfo(std::shared_ptr<ReadView const> lpLedger, AccountID const& account) = 0;

    //--------------------------------------------------------------------------
    //
    // Book functions
    //

    /**
     * Collects offers of an order book, in the order of the book directories.
     *
     * Each offer in the result has `quality`. The first offer of each owner
     * has `owner_funds`. Each offer of the issuer of an IOU also has it.
     * When one of the two assets is globally frozen, each offer of an owner
     * that is not the issuer of the asset that the offers sell also has it.
     * An offer that its owner cannot fund in full has `taker_gets_funded`
     * and `taker_pays_funded`.
     *
     * @param lpLedger The ledger to read. It must not be null.
     * @param book The order book.
     * @param uTakerID The account that takes the offers. No transfer fee is
     *        put on the funds of an owner when this account is the issuer of
     *        the asset that the offers sell.
     * @param bProof Not read.
     * @param iLimit The maximum number of offers to collect.
     * @param jvMarker Not read.
     * @param jvResult Receives the offers in the array `offers`.
     *
     * @note The function does not read @p bProof and @p jvMarker.
     */
    virtual void
    getBookPage(
        std::shared_ptr<ReadView const>& lpLedger,
        Book const& book,
        AccountID const& uTakerID,
        bool const bProof,
        unsigned int iLimit,
        json::Value const& jvMarker,
        json::Value& jvResult) = 0;

    //--------------------------------------------------------------------------

    // ledger proposal/close functions
    /**
     * Gives a proposal from a trusted validator to consensus.
     *
     * A proposal that is signed with a validator key of this server is not
     * given to consensus. The server writes an error to the log.
     *
     * @param peerPos The proposal.
     * @return Whether the caller relays the proposal. False for a proposal
     *         that is signed with a validator key of this server.
     */
    virtual bool
    processTrustedProposal(RCLCxPeerPos peerPos) = 0;

    /**
     * Handles a validation and sends it to the `validations` stream.
     *
     * An exception from the handling goes to the log and does not leave the
     * function.
     *
     * @param val The validation.
     * @param source Where the validation came from, for the log.
     * @return Whether the caller relays the validation: true for a trusted
     *         validation, and for each validation when the configuration
     *         relays untrusted validations.
     */
    virtual bool
    recvValidation(std::shared_ptr<STValidation> const& val, std::string const& source) = 0;

    /**
     * Tells each peer that this server has a transaction set.
     *
     * @param map The transaction set. It must not be null.
     * @param fromAcquire True if the server acquired the set from the
     *        network. Then the function also gives the set to consensus.
     */
    virtual void
    mapComplete(std::shared_ptr<SHAMap> const& map, bool fromAcquire) = 0;

    // network state machine
    /**
     * Starts a consensus round on the current open ledger.
     *
     * The function updates the trusted validators before the round starts.
     * When the server does not have the parent of the open ledger, no round
     * starts, and a server in OperatingMode::FULL goes to
     * OperatingMode::TRACKING.
     *
     * @param netLCL The hash of the last closed ledger of the network.
     * @param clog Receives text for the consensus log. Can be null.
     * @return True if the round started, false if the server does not have
     *         the parent of the open ledger.
     *
     * @note The function asserts that @p netLCL is not zero.
     */
    virtual bool
    beginConsensus(UInt256 const& netLCL, std::unique_ptr<std::stringstream> const& clog) = 0;

    /**
     * Does the work between two consensus rounds.
     *
     * The function finds the last closed ledger that the network prefers,
     * from the peers and the validations. It can change to that ledger, can
     * change the operating mode, and calls beginConsensus. It does not call
     * beginConsensus when it finds no last closed ledger.
     *
     * @param clog Receives text for the consensus log. Can be null.
     */
    virtual void
    endConsensus(std::unique_ptr<std::stringstream> const& clog) = 0;

    /**
     * Calls setMode with OperatingMode::FULL.
     *
     * @note The function does not change the standalone setting of the
     *       server. setMode can apply a lower mode than OperatingMode::FULL.
     */
    virtual void
    setStandAlone() = 0;

    /**
     * Starts the heartbeat timer, and the cluster timer when the server has
     * a cluster configured.
     */
    virtual void
    setStateTimer() = 0;

    /**
     * Sets the flag that the server needs a ledger from the network.
     */
    virtual void
    setNeedNetworkLedger() = 0;

    /**
     * Clears the flag that the server needs a ledger from the network.
     */
    virtual void
    clearNeedNetworkLedger() = 0;

    /**
     * Reports whether the server needs a ledger from the network.
     *
     * @return The flag that setNeedNetworkLedger sets.
     */
    virtual bool
    isNeedNetworkLedger() = 0;

    /**
     * Reports whether the server is fully in sync.
     *
     * @return True if the operating mode is OperatingMode::FULL and the
     *         server does not need a ledger from the network.
     */
    virtual bool
    isFull() = 0;

    /**
     * Sets the operating mode of the server.
     *
     * The function adjusts @p om before it applies it:
     * - OperatingMode::CONNECTED becomes OperatingMode::SYNCING when the
     *   validated ledger is less than one minute old.
     * - OperatingMode::SYNCING becomes OperatingMode::CONNECTED when the
     *   validated ledger is one minute old or more.
     * - A mode above OperatingMode::CONNECTED becomes
     *   OperatingMode::CONNECTED when isBlocked() is true.
     *
     * When the mode changes, the function records the transition in the
     * state accounting and publishes the server status.
     *
     * @param om The requested mode.
     */
    virtual void
    setMode(OperatingMode om) = 0;

    /**
     * Reports whether the server is blocked.
     *
     * @return True if isAmendmentBlocked() or isUNLBlocked() is true.
     */
    virtual bool
    isBlocked() = 0;

    /**
     * Reports whether the server is amendment blocked.
     *
     * @return The flag that setAmendmentBlocked sets.
     */
    virtual bool
    isAmendmentBlocked() = 0;

    /**
     * Marks the server as amendment blocked and calls setMode with
     * OperatingMode::CONNECTED.
     */
    virtual void
    setAmendmentBlocked() = 0;

    /**
     * Reports whether the server has an amendment warning.
     *
     * @return True if the flag that setAmendmentWarned sets is set. The note
     *         gives the exception.
     *
     * @note The result is false for a server that is amendment blocked, also
     *       when the amendment warning flag is set.
     */
    virtual bool
    isAmendmentWarned() = 0;

    /**
     * Sets the amendment warning flag.
     */
    virtual void
    setAmendmentWarned() = 0;

    /**
     * Clears the amendment warning flag.
     */
    virtual void
    clearAmendmentWarned() = 0;

    /**
     * Reports whether the server is UNL blocked.
     *
     * @return The flag that setUNLBlocked sets and clearUNLBlocked clears.
     */
    virtual bool
    isUNLBlocked() = 0;

    /**
     * Marks the server as UNL blocked and calls setMode with
     * OperatingMode::CONNECTED.
     */
    virtual void
    setUNLBlocked() = 0;

    /**
     * Clears the UNL blocked flag.
     *
     * @note The operating mode does not change.
     */
    virtual void
    clearUNLBlocked() = 0;

    /**
     * Calls setMode with OperatingMode::CONNECTED when the operating mode is
     * OperatingMode::FULL or OperatingMode::TRACKING.
     */
    virtual void
    consensusViewChange() = 0;

    /**
     * Returns the state of consensus, in its full form.
     *
     * @return The state as JSON.
     */
    virtual json::Value
    getConsensusInfo() = 0;

    /**
     * Builds the report of the `server_info` and `server_state` commands.
     *
     * @param human True for the form of `server_info`, false for the form
     *        of `server_state`.
     * @param admin True to include the members that only an admin gets.
     * @param counters True to include `counters` and `current_activities`.
     * @return The report.
     */
    virtual json::Value
    getServerInfo(bool human, bool admin, bool counters) = 0;

    /**
     * Clears the ledger acquisitions and the record of acquisitions that
     * failed.
     */
    virtual void
    clearLedgerFetch() = 0;

    /**
     * Returns a report of the ledger acquisitions.
     *
     * @return The report as JSON, from InboundLedgers::getInfo.
     */
    virtual json::Value
    getLedgerFetchInfo() = 0;

    /**
     * Accepts the current transaction tree, return the new ledger's sequence
     *
     * This API is only used via RPC with the server in STANDALONE mode and
     * performs a virtual consensus round, with all the transactions we are
     * proposing being accepted.
     *
     * @param consensusDelay The time that consensus adds to the timer of
     *        the simulated round, 100 ms when there is none.
     * @return The sequence of the open ledger after the round.
     * @throws std::runtime_error if the server is not in standalone mode.
     *
     * @note The function asserts standalone mode before the test that throws.
     */
    virtual std::uint32_t
    acceptLedger(std::optional<std::chrono::milliseconds> consensusDelay = std::nullopt) = 0;

    /**
     * Schedules a job that publishes the server status, when the fees differ
     * from the fees that the server published last.
     */
    virtual void
    reportFeeChange() = 0;

    /**
     * Gives a ledger to LocalTxs::sweep, which removes the local transactions
     * that the ledger makes obsolete.
     *
     * @param newValidLedger The ledger.
     */
    virtual void
    updateLocalTx(ReadView const& newValidLedger) = 0;

    /**
     * Returns the number of local transactions that the server holds.
     *
     * @return The result of LocalTxs::size.
     */
    virtual std::size_t
    getLocalTxCount() = 0;

    //--------------------------------------------------------------------------
    //
    // Monitoring: publisher side
    //
    /**
     * Publishes an accepted ledger.
     *
     * The function sends a `ledgerClosed` message to each subscriber of the
     * `ledger` stream, sends the book changes to each subscriber of the
     * `book_changes` stream, and publishes each transaction of the ledger.
     * The first call also starts each account history subscription that
     * did not start.
     *
     * @param lpAccepted The ledger. It must not be null.
     */
    virtual void
    pubLedger(std::shared_ptr<ReadView const> const& lpAccepted) = 0;

    /**
     * Sends a transaction that is not validated to each subscriber of the
     * `transactions_proposed` stream, and to each `accounts_proposed`
     * subscriber of an account that the transaction names. An inner transaction
     * of a batch is not sent.
     *
     * @param ledger The open ledger that the transaction was applied to.
     * @param transaction The transaction.
     * @param result The preliminary result of the transaction.
     */
    virtual void
    pubProposedTransaction(
        std::shared_ptr<ReadView const> const& ledger,
        std::shared_ptr<STTx const> const& transaction,
        TER result) = 0;

    /**
     * Sends a `validationReceived` message to each subscriber of the
     * `validations` stream.
     *
     * @param val The validation to publish.
     */
    virtual void
    pubValidation(std::shared_ptr<STValidation> const& val) = 0;

    /**
     * Adds the state accounting of the server to a JSON object.
     *
     * @param obj Receives `state_accounting`, which has the number of
     *        transitions and the duration for each operating mode, and
     *        `server_state_duration_us`. It also receives
     *        `initial_sync_duration_us` when that duration is not zero.
     */
    virtual void
    stateAccounting(json::Value& obj) = 0;

    /**
     * Total number of (book, subscriber) entries currently tracked.
     *
     * Counts every weak_ptr stored across every book in subBook_, NOT the
     * number of distinct subscribers and NOT the number of distinct
     * books: a single subscriber following N books contributes N entries.
     *
     * @return The number of entries.
     *
     * @note Diagnostic accessor; intended for tests and operator visibility
     *       into per-book subscription state. The returned value is a
     *       snapshot under the subscription lock.
     */
    virtual std::size_t
    getBookSubscribersCount() = 0;
};

}  // namespace xrpl
