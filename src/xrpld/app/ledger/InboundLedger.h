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
#include <xrpl/shamap/SHAMapNodeID.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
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

    /**
     * Stash data a peer sent for later processing.
     *
     * @param peer The peer that sent it.
     * @param data The data.
     * @param requested Whether it answers a request this node made of `peer`.
     * @return Whether the caller must dispatch processing.
     */
    bool
    gotData(
        std::weak_ptr<Peer> peer,
        std::shared_ptr<protocol::TMLedgerData> const& data,
        bool requested);

    using NeededHashT = Peer::ObjectRequest;

    /**
     * Return a json::ValueType::Object.
     */
    json::Value
    getJson(int);

    void
    runData();

    void
    touch()
    {
        lastAction_ = clock_.now();
    }

    ClockType::time_point
    getLastAction() const
    {
        return lastAction_;
    }

protected:
    // Protected so a test subclass can drive an acquisition through trigger(), done() and
    // onTimer().

    // Why trigger() is being run, which decides how deep a request goes and whether an
    // aggressive retry applies.
    enum class TriggerReason { Added, Reply, Timeout };

    /**
     * Ask for more nodes, or judge what has been collected.
     *
     * @param peer The peer to ask, or nullptr to ask everyone being tracked.
     * @param reason Why the acquisition is being triggered.
     * @return Whether a request was sent.
     */
    bool
    trigger(std::shared_ptr<Peer> const& peer, TriggerReason reason);

    /**
     * Settle the acquisition and signal whatever is waiting on it. Runs at most
     * once. Call under mtx_, which the flags written here require.
     */
    void
    done();

    /**
     * Give up after too many timeouts. Otherwise, after no progress, look
     * locally, add peers and ask every peer; after progress no peer was asked
     * for, ask the peers whose data made most of it for more (see
     * askUsefulPeers), then every peer for a few nodes. Call under mtx_.
     *
     * @param progress Whether data made progress since the last call.
     * @param sl The held lock.
     */
    void
    onTimer(bool progress, ScopedLockType& sl) override;

private:
    void
    filterNodes(std::vector<std::pair<SHAMapNodeID, UInt256>>& nodes, TriggerReason reason);

    std::vector<NeededHashT>
    getNeededHashes();

    void
    addPeers();

    void
    tryDB(node_store::Database& srcDB);

    std::size_t
    getPeerCount() const;

    std::weak_ptr<TimeoutCounter>
    pmDowncast() override;

    /**
     * Take the data a peer sent. Invalid data is logged through ledgerDataStream.
     *
     * @param peer The peer that sent it.
     * @param data The data.
     * @param requested Whether it answers a request this node made of `peer`.
     * @return The number of useful nodes, or -1 if the data was invalid.
     */
    int
    processData(
        std::shared_ptr<Peer> const& peer,
        protocol::TMLedgerData const& data,
        bool requested);

    /**
     * Record that data a peer sent made progress, if it did. Call under mtx_.
     *
     * @param san What the data added.
     * @param peer The peer that sent it.
     * @param requested Whether it answers a request made of that peer.
     */
    void
    noteProgress(SHAMapAddNode const& san, std::shared_ptr<Peer> const& peer, bool requested);

    /**
     * Ask peers whose unrequested data made progress for more, as runData() asks
     * the senders of replies: up to kMaxUsefulPeers, at random, of those that
     * sent at least half as many useful nodes as the best, or kReqNodes / 2 if
     * fewer, the most useful first, until one is sent nothing. The nodes they are
     * asked for stay open to the requests that follow, as these peers may not
     * answer. Call under mtx_, which each ask's walk of the map then holds.
     *
     * @param peers Each peer, with the useful nodes it sent.
     */
    void
    askUsefulPeers(std::map<std::weak_ptr<Peer>, std::int32_t, std::owner_less<>> const& peers);

    bool
    takeHeader(std::string_view data);

    /**
     * Fail the acquisition when the header cannot name a ledger: its account
     * hash is zero, as no ledger has an empty state map, or its close time
     * resolution is not one of kLedgerPossibleTimeResolutions. Both tryDB()
     * and takeHeader() judge the header here.
     *
     * @return Whether the acquisition was failed. Then failed_ is set and
     *         ledger_ is null.
     */
    bool
    failOnUnusableHeader();

    void
    receiveNode(
        std::shared_ptr<Peer> const& peer,
        protocol::TMLedgerData const& packet,
        bool requested,
        SHAMapAddNode& san);

    bool
    takeTxRootNode(std::string_view data, SHAMapAddNode& san);

    bool
    takeAsRootNode(std::string_view data, SHAMapAddNode& san);

    std::vector<UInt256>
    neededTxHashes(int max, SHAMapSyncFilter const* filter) const;

    std::vector<UInt256>
    neededStateHashes(int max, SHAMapSyncFilter const* filter) const;

    ClockType& clock_;
    ClockType::time_point lastAction_;

    std::shared_ptr<Ledger> ledger_;
    bool haveHeader_{false};
    bool haveState_{false};
    bool haveTransactions_{false};
    bool signaled_{false};
    bool byHash_{true};
    // Whether data no peer was asked for made progress since the last timer tick, so that tick
    // asks every peer for a few nodes.
    bool askOnTimer_{false};
    // The useful nodes each peer sent unrequested since the last timer tick, which asks the most
    // useful of them (askUsefulPeers). A peer a reply asks for more is removed.
    std::map<std::weak_ptr<Peer>, std::int32_t, std::owner_less<>> askOnTimerPeers_;
    std::uint32_t seq_;
    Reason const reason_;

    std::set<UInt256> recentNodes_;

    SHAMapAddNode stats_;

    // Data received from a peer, and whether it answers a request this node made of that peer.
    struct ReceivedData
    {
        std::weak_ptr<Peer> peer;
        std::shared_ptr<protocol::TMLedgerData> data;
        bool requested{};
    };

    std::mutex receivedDataLock_;
    std::vector<ReceivedData> receivedData_;
    bool receiveDispatched_{false};
    std::unique_ptr<PeerSet> peerSet_;
};

}  // namespace xrpl
