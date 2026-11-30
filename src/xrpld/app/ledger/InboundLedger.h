#pragma once

#include <xrpld/app/ledger/detail/TimeoutCounter.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerSet.h>

#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/nodestore/Database.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapAddNode.h>
#include <xrpl/shamap/SHAMapMissingNode.h>
#include <xrpl/shamap/SHAMapNodeID.h>
#include <xrpl/telemetry/SpanGuard.h>

#include <xrpl.pb.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>  // IWYU pragma: keep
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl {

// A ledger we are trying to acquire
class InboundLedger : public TimeoutCounter,
                      public std::enable_shared_from_this<InboundLedger>,
                      public CountedObject<InboundLedger>
{
public:
    using ClockType = beast::AbstractClock<std::chrono::steady_clock>;

    // These are the reasons we might acquire a ledger
    enum class Reason {
        HISTORY,    // Acquiring past ledger
        GENERIC,    // Generic other reasons
        CONSENSUS,  // We believe the consensus round requires this ledger
    };

    /**
     * How long to wait between retries, and so how long one timeout takes.
     */
    static constexpr std::chrono::milliseconds kRetryInterval{3000};

    /**
     * @param app The application to run in.
     * @param hash The ledger to acquire.
     * @param seq Its sequence, or zero if not known yet.
     * @param reason Why it is being acquired.
     * @param clock The clock touch() records against.
     * @param peerSet Which peers to ask, and how to reach them.
     * @param retryInterval How long to wait between retries. TimeoutCounter
     *        requires more than 10ms and less than 30s.
     */
    InboundLedger(
        Application& app,
        UInt256 const& hash,
        std::uint32_t seq,
        Reason reason,
        ClockType& clock,
        std::unique_ptr<PeerSet> peerSet,
        std::chrono::milliseconds retryInterval = kRetryInterval);

    ~InboundLedger() override;

    // Called when another attempt is made to fetch this same ledger
    void
    update(std::uint32_t seq);

    /**
     * Returns true if we got all the data.
     */
    bool
    isComplete() const
    {
        return complete_;
    }

    /**
     * Returns false if we failed to get the data.
     */
    bool
    isFailed() const
    {
        return failed_;
    }

    /**
     * The acquired ledger.
     *
     * A failed acquisition may still hold a partially built ledger, which
     * getJson() reports on, so ledger_ is kept while this answers nullptr.
     *
     * @return The ledger, or nullptr before a header is obtained and once the
     *         acquisition has failed.
     */
    std::shared_ptr<Ledger const>
    getLedger() const
    {
        return failed_ ? nullptr : ledger_;
    }

    std::uint32_t
    getSeq() const
    {
        return seq_;
    }

    bool
    checkLocal();
    void
    init(ScopedLockType& collectionLock);

    bool
    gotData(std::weak_ptr<Peer>, std::shared_ptr<protocol::TMLedgerData> const&);

    using NeededHashT = std::pair<protocol::TMGetObjectByHash::ObjectType, UInt256>;

    /**
     * Return a json::ValueType::Object.
     */
    json::Value
    getJson(int);

    void
    runData();

    /**
     * Mark this acquire as still alive, so the sweeper does not reclaim it.
     *
     * InboundLedgers::sweep() destroys any acquire whose last action is more
     * than a minute old, and that destruction is what the telemetry reports as
     * `outcome=abandoned`. Anything that represents real progress must therefore
     * call this, or a fetch that is working normally can be deleted for looking
     * idle.
     *
     * @note Thread-safe and lock-free: a relaxed store of the clock's tick
     *       count. Called from peer threads on the receive path, from the
     *       acquiring thread, and read by the sweeper on the timer thread, so it
     *       cannot be a plain member.
     */
    void
    touch()
    {
        lastAction_.store(clock_.now().time_since_epoch().count(), std::memory_order_relaxed);
    }

    /**
     * When this acquire last made progress, for the sweeper's age check.
     *
     * @note Thread-safe and lock-free: a relaxed load. A value one tick stale is
     *       acceptable against a 60-second sweep interval.
     */
    ClockType::time_point
    getLastAction() const
    {
        return ClockType::time_point{
            ClockType::duration{lastAction_.load(std::memory_order_relaxed)}};
    }

    /**
     * Outstanding missing SHAMap nodes in one of this acquire's two trees.
     *
     * Refreshed by trigger() after each getMissingNodes() sweep, which already
     * computes the count as a byproduct of its walk — this accessor adds no
     * traversal of its own and does not take the acquire lock.
     *
     * Read by the telemetry observable-gauge callback (~10 s cadence). A count
     * that stays flat and non-zero across ticks means the acquire will never
     * finish; a shrinking count means it is slow but alive.
     *
     * @param type Which tree to report: SHAMapType::TRANSACTION selects the
     *        transaction tree, every other value selects the account-state tree.
     * @return Node count from the most recent sweep of that tree; 0 before the
     *         first sweep and after the tree completes.
     *
     * @note Thread-safe and lock-free: a relaxed atomic load. The reader
     *       tolerates a value one sweep out of date.
     */
    [[nodiscard]] int
    getMissingNodeCount(SHAMapType type) const noexcept;

    /**
     * Number of peer packets stashed in receivedData_ awaiting processing.
     *
     * A deep stash means node data is arriving faster than runData() can apply
     * it, which is a processing bottleneck rather than a peer-supply one.
     *
     * @return Current stash depth; 0 when nothing is pending.
     *
     * @note Thread-safe and lock-free: a relaxed atomic load of a counter
     *       mirrored on every push/drain, so it never blocks the receive path
     *       nor waits on receivedDataLock_.
     */
    [[nodiscard]] std::size_t
    getReceivedDataDepth() const noexcept;

protected:
    // Protected so a test subclass can drive an acquisition through trigger() and done().

    // Why trigger() is being run, which decides how deep a request goes and whether an
    // aggressive retry applies.
    enum class TriggerReason { Added, Reply, Timeout };

    /**
     * Ask for more nodes, or judge what has been collected.
     *
     * @param peer The peer to ask, or nullptr to ask everyone being tracked.
     * @param reason Why the acquisition is being triggered.
     */
    void
    trigger(std::shared_ptr<Peer> const& peer, TriggerReason reason);

    /**
     * Settle the acquisition and signal whatever is waiting on it. Runs at most
     * once. Call under mtx_, which the flags written here require.
     */
    void
    done();

private:
    void
    filterNodes(std::vector<std::pair<SHAMapNodeID, UInt256>>& nodes, TriggerReason reason);

    std::vector<NeededHashT>
    getNeededHashes();

    void
    addPeers();

    void
    tryDB(node_store::Database& srcDB);

    void
    onTimer(bool progress, ScopedLockType& sl) override;

    /**
     * Count this acquisition as completed, at most once.
     *
     * done() is not the only place an acquisition finishes: init() can satisfy
     * one entirely from the local store and return without ever reaching
     * done(). Both call this, and the completionCounted_ latch makes the
     * second call a no-op, so a completion is counted exactly once however it
     * was reached.
     *
     * Does nothing unless the acquisition actually succeeded, so a failed or
     * still-running acquisition is never counted.
     */
    void
    recordCompletionOnce();

    std::size_t
    getPeerCount() const;

    std::weak_ptr<TimeoutCounter>
    pmDowncast() override;

    int
    processData(std::shared_ptr<Peer> peer, protocol::TMLedgerData const& data);

    bool
    takeHeader(std::string_view data);

    /**
     * Fail the acquisition when the header's account hash is zero. No ledger
     * has an empty state map, so such a header cannot name a ledger. Both
     * tryDB() and takeHeader() judge the header here.
     *
     * @return Whether the acquisition was failed. Then failed_ is set and
     *         ledger_ is null.
     */
    bool
    failOnZeroAccountHash();

    void
    receiveNode(
        std::shared_ptr<Peer> const& peer,
        protocol::TMLedgerData const& packet,
        SHAMapAddNode& san);

    bool
    takeTxRootNode(std::string_view data, SHAMapAddNode& san);

    bool
    takeAsRootNode(std::string_view data, SHAMapAddNode& san);

    std::vector<UInt256>
    neededTxHashes(int max, SHAMapSyncFilter const* filter) const;

    std::vector<UInt256>
    neededStateHashes(int max, SHAMapSyncFilter const* filter) const;

    /**
     * Re-publish the missing-node counts from the completion flags.
     *
     * Called under mtx_ wherever a tree flips to complete. A tree that needs no
     * more nodes must publish 0: otherwise the last sweep's count lingers and a
     * finished acquire keeps reporting a flat non-zero, which is exactly the
     * "permanently stuck" reading the gauge exists to detect. Idempotent, so it
     * is safe to call from every flip site.
     */
    void
    refreshMissingNodeCounts() noexcept;

    /**
     * Zero the missing-node counts because this acquire has finished.
     *
     * Unconditional, so it also clears after a timeout or failure, where the
     * have-tree flags are never set and the flag-guarded refresh would leave a
     * stale non-zero count visible to the gauge.
     */
    void
    clearMissingNodeCounts() noexcept;

    /**
     * Fold one processed batch into the acquire totals and emit its telemetry.
     *
     * Both processData() branches (header batch and node batch) finished with
     * the same three steps, so they share this one helper: mark progress, add to
     * stats_, and emit the per-outcome add-node counters.
     *
     * @param san Outcome tally for the batch just processed.
     * @return Number of good nodes in the batch, which is processData()'s
     *         "useful data from this peer" return value.
     *
     * @note Called once per received packet, after the per-node loop inside
     *       receiveNode() has completed. The tallies are already aggregated, so
     *       the counters are emitted once per batch and never per node.
     * @note Call with mtx_ held, as both call sites already do.
     */
    int
    recordBatchOutcome(SHAMapAddNode const& san);

    /**
     * End the acquire span exactly once, stamping the outcome it reached.
     *
     * An acquire can leave through three exits: done(), the local-store
     * shortcut in init(), and the destructor. The destructor ends an acquire
     * that the sweep dropped after a minute idle, or that shutdown or an admin
     * fetch_info clear dropped. Every exit calls this, so the span always
     * carries an `outcome`. A span the destructor ends lasts until destruction,
     * so its duration is not a fetch time.
     *
     * A `failed` acquire also gets span status Error. Success and `abandoned`
     * stay Unset: instrumentation should not set Ok, and a clean shutdown
     * drops every acquire in flight.
     *
     * The outcome is derived from the acquire's own flags rather than passed
     * in, so no call site can label an exit wrongly:
     *   failed_ -> "failed", else complete_ -> "complete", else "abandoned".
     * "abandoned" therefore means exactly "destroyed with no result".
     *
     * Idempotent: the span handle is cleared here, so the second and later
     * calls do nothing. A no-op when telemetry is disabled (the guard is
     * inactive) or when the span was never created.
     *
     * @param mayReadPeerCount Whether this caller can safely look up how many
     *        peers are still reachable. The destructor passes false because it
     *        can run while InboundLedgers holds its collection lock, and the
     *        lookup would take the Overlay lock underneath it. The lookup walks
     *        the peer set taking that lock per peer, so it is made here, at its
     *        point of use, rather than by every caller: an inactive span then
     *        never pays for it.
     *
     * @note noexcept, and every fallible step is wrapped, because the
     *       destructor calls this: an escaping exception there would
     *       terminate the process during unwinding.
     * @note Called once per acquire exit, never on a per-SHAMap-node path.
     */
    void
    finalizeAcquireSpan(bool mayReadPeerCount) noexcept;

    /**
     * Open the span for the fetch phase now in progress and close any phase
     * whose data has arrived.
     *
     * One acquire is really three sequential fetches -- the header, then the
     * account-state tree, then the transaction tree -- and on a fresh sync the
     * state tree dominates. The parent span is flat, so it cannot say which of
     * the three a stuck acquire is stuck in. These child spans can.
     *
     * Written as an idempotent state sync over the `have*_` flags rather than
     * as open/close calls scattered through the fetch code: the flags are the
     * real phase boundary, so deriving the span state from them cannot drift
     * out of step with the fetch, and the function is safe to call from any
     * progress point however often.
     *
     * The tree phases never open before the header arrives, because the header
     * is what names their root hashes -- until then there is nothing to fetch.
     *
     * @note noexcept and allocation-free on the disabled path: with telemetry
     *       off the parent span is inactive, so no child is ever created.
     * @note Call with mtx_ held, as every call site does. Called at phase
     *       boundaries and per received packet, never per SHAMap node.
     */
    void
    syncPhaseSpans() noexcept;

    /**
     * Start one phase child span, parented to the acquire span.
     *
     * Parented through the acquire span's captured context rather than the
     * thread's ambient context, so a phase opened on a JtLedgerData worker
     * still lands under the right acquire.
     *
     * @param span  The phase span handle to fill; untouched if already open.
     * @param name  Full span name from LedgerSpanNames.h.
     *
     * @note A no-op when the acquire span is absent or inactive, which is what
     *       makes the whole phase-span feature cost nothing when telemetry is
     *       disabled.
     */
    void
    beginPhaseSpan(std::optional<telemetry::SpanGuard>& span, std::string_view name) noexcept;

    /**
     * End one phase child span exactly once, stamping its outcome.
     *
     * Idempotent by the same rule as finalizeAcquireSpan(): the handle is
     * cleared, so a later call finds nothing and cannot overwrite the outcome
     * the real phase end recorded.
     *
     * @param span         The phase span handle to end.
     * @param complete     Whether this phase's data was fully assembled.
     * @param missingNodes Nodes still outstanding in this phase's tree, or
     *        nullopt for the header phase, which has no tree.
     *
     * @note noexcept, and the attribute writes are wrapped, because this is
     *       reached from ~InboundLedger via finalizeAcquireSpan().
     */
    void
    endPhaseSpan(
        std::optional<telemetry::SpanGuard>& span,
        bool complete,
        std::optional<int> missingNodes) noexcept;

    ClockType& clock_;

    /**
     * Tick count of the last action, as the clock's duration rep.
     *
     * Stored as the raw rep rather than a `time_point` so it can be atomic: the
     * receive path writes it from peer threads while InboundLedgers::sweep()
     * reads it from the timer thread. Relaxed on both sides -- the sweeper
     * compares against a 60-second threshold, so a value one tick out of date
     * cannot change its decision.
     */
    std::atomic<ClockType::duration::rep> lastAction_;

    std::shared_ptr<Ledger> ledger_;
    bool haveHeader_{false};
    bool haveState_{false};
    bool haveTransactions_{false};
    bool signaled_{false};
    /**
     * Whether this acquisition has already been counted as completed.
     *
     * Separate from signaled_ because the two guard different things:
     * signaled_ makes the done() state machine idempotent, while this makes
     * the counter idempotent across the two independent exits that finish an
     * acquisition (done() and init()'s local-hit path). Always accessed under
     * mtx_.
     */
    bool completionCounted_{false};
    bool byHash_{true};
    std::uint32_t seq_;
    Reason const reason_;

    std::set<UInt256> recentNodes_;

    SHAMapAddNode stats_;

    // Data we have received from peers
    std::mutex receivedDataLock_;
    std::vector<std::pair<std::weak_ptr<Peer>, std::shared_ptr<protocol::TMLedgerData>>>
        receivedData_;
    bool receiveDispatched_{false};
    std::unique_ptr<PeerSet> peerSet_;

    /**
     * Outstanding missing nodes in the account-state tree, as counted by the
     * last getMissingNodes() sweep in trigger(). Relaxed atomic: written by the
     * acquiring thread, read by the telemetry gauge callback, and a value one
     * sweep stale is acceptable for a ~10 s gauge.
     */
    std::atomic<int> missingStateNodes_{0};

    /**
     * Outstanding missing nodes in the transaction tree. Same ownership and
     * staleness contract as missingStateNodes_.
     */
    std::atomic<int> missingTxNodes_{0};

    /**
     * Mirror of receivedData_.size(), maintained under receivedDataLock_ on
     * every push and drain. Exists so the telemetry gauge callback can read the
     * depth without contending for that lock on the node-receive path.
     */
    std::atomic<std::size_t> receivedDataDepth_{0};

    /**
     * Spans the acquire lifecycle: started in init(), ended by
     * finalizeAcquireSpan() with the outcome (complete/failed/abandoned),
     * timeout count, and peer count. This span is the only signal for
     * back-fill / fork-recovery cost; no other span or metric covers it.
     * Held for the object's whole lifetime so the destructor can still stamp
     * an outcome on a fetch that never reached done().
     * Thread-free: emplaced by the acquiring thread, reset on a JtLedgerData
     * worker or in the destructor. A SpanGuard owns no thread-local Scope, so
     * it can be destroyed on any thread without corrupting the origin
     * thread's context stack.
     */
    std::optional<telemetry::SpanGuard> acquireSpan_;

    /**
     * Child spans for the three fetch phases of this acquire, each a child of
     * acquireSpan_ and each open only while its phase is in progress.
     *
     * Present so a stuck acquire names the phase it is stuck in: on a fresh
     * sync the account-state tree is nearly all of the work, and the flat
     * parent span cannot separate it from the small transaction tree or from
     * the header wait that gates both.
     *
     * Same ownership contract as acquireSpan_: written under mtx_ or from the
     * destructor, and thread-free, so a phase may be ended on whichever worker
     * receives its last node.
     */
    std::optional<telemetry::SpanGuard> headerSpan_;
    std::optional<telemetry::SpanGuard> asTreeSpan_;
    std::optional<telemetry::SpanGuard> txTreeSpan_;

    /**
     * True once the acquire has exhausted its timeout budget, so each phase
     * still open at that point reports `timeout` rather than `abandoned`.
     * Distinct from `failed_`, which the same path also sets: `failed_` is how
     * the timer loop stops, while this is what says the cause was peers not
     * supplying data rather than data that would not apply.
     */
    bool timedOut_{false};
};

}  // namespace xrpl
