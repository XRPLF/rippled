#pragma once

#include <xrpld/app/ledger/detail/TimeoutCounter.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerSet.h>

#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapAddNode.h>
#include <xrpl/shamap/SHAMapNodeID.h>
#include <xrpl/shamap/SHAMapTreeNode.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace xrpl {

// VFALCO TODO rename to PeerTxRequest
// A transaction set we are trying to acquire
class TransactionAcquire : public TimeoutCounter,
                           public std::enable_shared_from_this<TransactionAcquire>,
                           public CountedObject<TransactionAcquire>
{
public:
    using pointer = std::shared_ptr<TransactionAcquire>;

    /**
     * How long to wait between retries, and so how long one timeout takes.
     */
    static constexpr std::chrono::milliseconds kRetryInterval{250};

    /**
     * @param app The application to run in.
     * @param hash The set to acquire.
     * @param peerSet Which peers to ask, and how to reach them.
     * @param retryInterval How long to wait between retries. TimeoutCounter
     *        requires more than 10ms and less than 30s.
     */
    TransactionAcquire(
        Application& app,
        UInt256 const& hash,
        std::unique_ptr<PeerSet> peerSet,
        std::chrono::milliseconds retryInterval = kRetryInterval);
    ~TransactionAcquire() override = default;

    /**
     * Take nodes a peer sent for this set.
     *
     * @param data The nodes.
     * @param peer The peer that sent them.
     * @param requested Whether they answer a request this node made of `peer`;
     *        only then is `peer` asked for more.
     * @return Useful if any node was added, duplicate if none was, invalid if
     *         any was invalid, or empty if the set is done.
     */
    SHAMapAddNode
    takeNodes(
        std::vector<std::pair<SHAMapNodeID, SHAMapTreeNodePtr>> data,
        std::shared_ptr<Peer> const& peer,
        bool requested);

    /**
     * Whether takeNodes() would use nodes for this set now, as a best-effort check before
     * parsing: takeNodes() checks again under the lock.
     *
     * A failed set uses none until stillNeed() revives it.
     *
     * @return false if the set is complete or has failed; true while another thread holds the
     *         set's lock, rather than waiting for it.
     */
    [[nodiscard]] bool
    wantsNodes() const;

    void
    init(int startPeers);

    /**
     * Resume a timed-out acquisition, or leave a running one alone.
     *
     * Always clamps the timeout count. An acquisition that failed has its timer
     * chain stopped, so this also clears the failed flag and restarts the timer;
     * one that is still running already has a timer pending.
     */
    void
    stillNeed();

protected:
    // Kept protected so a test subclass can read the map's state and drive the timer.
    // Production callers reach a set through InboundTransactions.
    std::shared_ptr<SHAMap> map_;

    /**
     * Give up after too many timeouts. Otherwise ask every peer after progress
     * no peer was asked for, on the first tick without progress after a reply
     * that added nothing, or after kNormTimeouts timeouts. Then add a peer, or
     * the starting number of peers if none is tracked.
     * Call under mtx_.
     *
     * @param progress Whether data made progress since the last call.
     * @param sl The held lock.
     */
    void
    onTimer(bool progress, ScopedLockType& sl) override;

private:
    bool haveRoot_{false};
    // Whether data no peer was asked for added nodes since the last timer tick, so that tick asks
    // every peer for the rest. A reply that asks its sender for the rest clears it.
    bool askOnTimer_{false};
    // Whether a reply added no node, so the next tick without progress asks every peer. Only such
    // a tick clears it, so a later reply that asks its own sender does not cancel it. It covers a
    // peer that stops; one that keeps sending a node per tick holds it off.
    bool askAfterDuplicate_{false};
    std::unique_ptr<PeerSet> peerSet_;
    std::size_t startPeers_{1};

    /**
     * Settle the acquired set and hand it on, or report the failure. Call under
     * mtx_. Runs once per outcome, and a stillNeed() revival gives one object a
     * second outcome.
     */
    void
    done();

    /**
     * Add peers to ask for the set, and ask them.
     *
     * @param limit The most peers to add.
     * @param candidates Only peers that announced the set, or any peer, ranked
     *        by a score that favors announcers.
     */
    void
    addPeers(std::size_t limit, PeerSet::Candidates candidates);

    /**
     * Ask for the nodes still missing, or settle the set once none are.
     *
     * @param peer The peer to ask, or nullptr to ask every peer being tracked.
     * @param ask Whether to ask. If not, the set is only settled if complete.
     */
    void
    trigger(std::shared_ptr<Peer> const& peer, bool ask = true);
    std::weak_ptr<TimeoutCounter>
    pmDowncast() override;
};

}  // namespace xrpl
