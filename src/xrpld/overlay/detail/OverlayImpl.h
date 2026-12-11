#pragma once

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/Slot.h>
#include <xrpld/overlay/detail/Handshake.h>
#include <xrpld/overlay/detail/ManifestLookup.h>
#include <xrpld/overlay/detail/TrafficCount.h>
#include <xrpld/overlay/detail/TxMetrics.h>
#include <xrpld/peerfinder/detail/StoreSqdb.h>
#include <xrpld/rpc/ServerHandler.h>

#include <xrpl/basics/Resolver.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/UptimeClock.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/insight/Collector.h>
#include <xrpl/beast/insight/Gauge.h>
#include <xrpl/beast/insight/Hook.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/PropertyStream.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/peerfinder/PeerfinderManager.h>
#include <xrpl/peerfinder/Slot.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/Writer.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/basic_waitable_timer.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/container/flat_map.hpp>

#include <xrpl.pb.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl {

namespace detail {

/**
 * Group serialized manifests into TMManifests messages of at most `budget`
 * bytes of payload and at most `maxEntries` manifests each.
 *
 * @param manifests Serialized manifests, each at most @ref kMaxManifestBytes.
 * @param budget The largest payload of one message:
 *        @ref kMaxManifestsMessageBytes between peers.
 * @param maxEntries The largest number of manifests in one message:
 *        @ref maxManifestsMessageEntries between peers. A message holds one
 *        manifest when this is 0.
 * @return The messages, holding `manifests` in their order; none for no
 *         manifests.
 */
[[nodiscard]] std::vector<protocol::TMManifests>
splitManifests(std::vector<std::string> manifests, std::size_t budget, std::size_t maxEntries);

}  // namespace detail

class PeerImp;
class BasicConfig;

class OverlayImpl : public Overlay, public reduce_relay::SquelchHandler
{
public:
    class Child
    {
    protected:
        OverlayImpl& overlay_;

        explicit Child(OverlayImpl& overlay);

    public:
        virtual ~Child();
        virtual void
        stop() = 0;
    };

private:
    using ClockType = std::chrono::steady_clock;
    using SocketType = boost::asio::ip::tcp::socket;
    using AddressType = boost::asio::ip::address;
    using EndpointType = boost::asio::ip::tcp::endpoint;
    using ErrorCode = boost::system::error_code;

    struct Timer : Child, std::enable_shared_from_this<Timer>
    {
        boost::asio::basic_waitable_timer<ClockType> timer;
        bool stopping{false};

        explicit Timer(OverlayImpl& overlay);

        void
        stop() override;

        void
        asyncWait();

        void
        onTimer(ErrorCode ec);
    };

    Application& app_;
    boost::asio::io_context& ioContext_;
    std::optional<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> work_;
    boost::asio::strand<boost::asio::io_context::executor_type> strand_;
    mutable std::recursive_mutex mutex_;  // VFALCO use std::mutex
    std::condition_variable_any cond_;
    std::weak_ptr<Timer> timer_;
    boost::container::flat_map<Child*, std::weak_ptr<Child>> list_;
    Setup setup_;
    beast::Journal const journal_;
    ServerHandler& serverHandler_;
    resource::Manager& resourceManager_;
    peer_finder::StoreSqdb store_;
    std::unique_ptr<peer_finder::Manager> peerFinder_;
    TrafficCount traffic_;
    HashMap<std::shared_ptr<peer_finder::Slot>, std::weak_ptr<PeerImp>> peers_;
    HashMap<Peer::ID, std::weak_ptr<PeerImp>> ids_;
    Resolver& resolver_;
    std::atomic<Peer::ID> nextId_;
    int timerCount_{0};
    std::atomic<uint64_t> jqTransOverflow_{0};
    std::atomic<uint64_t> peerDisconnects_{0};
    std::atomic<uint64_t> peerDisconnectsCharges_{0};

    reduce_relay::Slots<UptimeClock> slots_;

    // Transaction reduce-relay metrics
    metrics::TxMetrics txMetrics_;

    // The messages with the list of manifests we send to peers
    std::vector<std::shared_ptr<Message>> manifestMessages_;
    // Used to track whether we need to update the cached list of manifests
    std::optional<std::uint32_t> manifestListSeq_;
    // Whether manifestMessages_ was built with QuantumUOV enabled: only then does it hold a
    // manifest with a uov key
    bool manifestListUovEnabled_ = false;
    // Protects the message and the sequence list of manifests
    std::mutex manifestLock_;

    // Inbound manifest intake queue. Manifest messages received from peers
    // are enqueued here and drained by a single JtManifest job, so manifest
    // processing is serialized and can never fan out across the worker pool
    // (the condition that let a manifest flood starve consensus). The queue
    // is bounded by both a message count (tuning::kMaxManifestQueue) and a
    // byte budget (tuning::kMaxManifestQueueBytes); overflow is tail-dropped.
    // A per-peer cap limits any single peer.
    struct QueuedManifest
    {
        std::shared_ptr<protocol::TMManifests> message;
        // weak_ptr so a queued message does not extend the sending peer's
        // lifetime: if the peer disconnects before its message is drained, the
        // lock() below yields null and the message is skipped. This also keeps
        // any queue remainder left at shutdown from holding Child references
        // that OverlayImpl::stop() waits on.
        std::weak_ptr<PeerImp> from;
        // Sender id; used to decrement at pop time.
        Peer::ID fromId{0};
        // In-memory size of message (SpaceUsedLong), computed once at enqueue
        // (outside the lock) so the byte budget tracks retained heap with plain
        // integer ops.
        std::size_t bytes{0};
    };

    std::mutex manifestQueueMutex_;
    std::queue<QueuedManifest> manifestQueue_;
    bool manifestJobRunning_{false};
    // Running sum of QueuedManifest::bytes for the queued messages; enforces
    // tuning::kMaxManifestQueueBytes. Guarded by manifestQueueMutex_.
    std::size_t manifestQueueBytes_{0};

    // Per-peer queued count; the entry is erased once it
    // returns to zero. Guarded by manifestQueueMutex_.
    struct PeerManifestState
    {
        std::size_t queued{0};
    };

    std::unordered_map<Peer::ID, PeerManifestState> manifestQueueByPeer_;

    // Messages rejected for exceeding per-peer cap.
    std::uint64_t manifestPerPeerCapHits_{0};
    // Intake metrics, all guarded by manifestQueueMutex_.
    std::size_t manifestQueueHighWater_{0};
    std::uint64_t manifestOverflowCount_{0};
    // Queued messages skipped at drain time because the sending peer had
    // disconnected (QueuedManifest::from expired). A new drop path relative to
    // the old strong-ref job; fires most under the reconnect storms this bound
    // targets. Guarded by manifestQueueMutex_.
    std::uint64_t manifestDeadPeerDrops_{0};

    // Finds the uov key forms of validator references in the ledger
    ManifestLookup manifestLookup_;

    //--------------------------------------------------------------------------

public:
    OverlayImpl(
        Application& app,
        Setup setup,
        ServerHandler& serverHandler,
        resource::Manager& resourceManager,
        Resolver& resolver,
        boost::asio::io_context& ioContext,
        BasicConfig const& config,
        beast::insight::Collector::Ptr const& collector);

    OverlayImpl(OverlayImpl const&) = delete;
    OverlayImpl&
    operator=(OverlayImpl const&) = delete;

    void
    start() override;

    void
    stop() override;

    peer_finder::Manager&
    peerFinder()
    {
        return *peerFinder_;
    }

    resource::Manager&
    resourceManager()
    {
        return resourceManager_;
    }

    /**
     * Returns the lookup of uov key forms in the last validated ledger, for a
     * validator reference that the manifest cache does not hold.
     */
    ManifestLookup&
    manifestLookup()
    {
        return manifestLookup_;
    }

    Setup const&
    setup() const
    {
        return setup_;
    }

    Handoff
    onHandoff(
        std::unique_ptr<StreamType>&& bundle,
        HttpRequestType&& request,
        EndpointType remoteEndpoint) override;

    void
    connect(beast::ip::Endpoint const& remoteEndpoint) override;

    int
    limit() override;

    std::size_t
    size() const override;

    json::Value
    json() override;

    PeerSequence
    getActivePeers() const override;

    /**
     * Get active peers excluding peers in toSkip.
     * @param toSkip peers to skip
     * @param active a number of active peers
     * @param disabled a number of peers with tx reduce-relay
     *     feature disabled
     * @param enabledInSkip a number of peers with tx reduce-relay
     *     feature enabled and in toSkip
     * @return active peers less peers in toSkip
     */
    PeerSequence
    getActivePeers(
        std::set<Peer::ID> const& toSkip,
        std::size_t& active,
        std::size_t& disabled,
        std::size_t& enabledInSkip) const;

    void
    checkTracking(std::uint32_t) override;

    std::shared_ptr<Peer>
    findPeerByShortID(Peer::ID const& id) const override;

    std::shared_ptr<Peer>
    findPeerByPublicKey(PublicKey const& pubKey) override;

    void
    broadcast(protocol::TMProposeSet const& m) override;

    void
    broadcast(protocol::TMValidation const& m) override;

    std::set<Peer::ID>
    relay(protocol::TMProposeSet const& m, UInt256 const& uid, PublicKey const& validator) override;

    std::set<Peer::ID>
    relay(
        protocol::TMValidation const& message,
        UInt256 const& uid,
        PublicKey const& validator,
        bool isTrusted) override;

    void
    relay(UInt256 const&, protocol::TMTransaction const& tx, std::set<Peer::ID> const& skip)
        override;

    void
    relay(STTx const& tx, protocol::TMTransaction const& m, std::set<Peer::ID> const& toSkip)
        override;

    /**
     * The manifests this node sends a peer, split so that no message is
     * larger than @ref kMaxManifestsMessageBytes or holds more entries than
     * @ref maxManifestsMessageEntries gives for this node's configuration.
     * They hold a manifest with a uov key only while QuantumUOV is in the last
     * validated ledger.
     *
     * @return The messages; none when the cache holds no manifest.
     */
    std::vector<std::shared_ptr<Message>>
    getManifestsMessages();

    //--------------------------------------------------------------------------
    //
    // OverlayImpl
    //

    void
    addActive(std::shared_ptr<PeerImp> const& peer);

    void
    remove(std::shared_ptr<peer_finder::Slot> const& slot);

    /**
     * Called when a peer has connected successfully
     * This is called after the peer handshake has been completed and during
     * peer activation. At this point, the peer address and the public key
     * are known.
     */
    void
    activate(std::shared_ptr<PeerImp> const& peer);

    // Called when an active peer is destroyed.
    void
    onPeerDeactivate(Peer::ID id);

    // UnaryFunc will be called as
    //  void(std::shared_ptr<PeerImp>&&)
    //
    template <class UnaryFunc>
    void
    forEach(UnaryFunc&& f) const
    {
        std::vector<std::weak_ptr<PeerImp>> wp;
        {
            std::scoped_lock const lock(mutex_);

            // Iterate over a copy of the peer list because peer
            // destruction can invalidate iterators.
            wp.reserve(ids_.size());

            for (auto& x : ids_)
                wp.push_back(x.second);
        }

        for (auto const& w : wp)
        {
            // NOLINTNEXTLINE(misc-const-correctness) moved into f
            if (auto p = w.lock())
                f(std::move(p));
        }
    }

    // Called when TMManifests is received from a peer. Enqueues the message
    // onto the bounded intake queue and starts the single drain job if one is
    // not already running. Tail-drops (without charging) when either the
    // message-count or byte-budget bound is reached. bytes is the message's
    // in-memory size (SpaceUsedLong), computed by the caller outside the queue
    // lock. Cheap enough to run on the peer's IO strand.
    void
    enqueueManifests(
        std::shared_ptr<protocol::TMManifests> const& m,
        std::shared_ptr<PeerImp> const& from,
        std::size_t bytes);

    static bool
    isPeerUpgrade(HttpRequestType const& request);

    template <class Body>
    static bool
    isPeerUpgrade(boost::beast::http::response<Body> const& response)
    {
        if (!isUpgrade(response))
            return false;
        return response.result() == boost::beast::http::status::switching_protocols;
    }

    template <class Fields>
    static bool
    isUpgrade(boost::beast::http::header<true, Fields> const& req)
    {
        if (req.version() < 11)
            return false;
        if (req.method() != boost::beast::http::verb::get)
            return false;
        if (!boost::beast::http::token_list{req["Connection"]}.exists("upgrade"))
            return false;
        return true;
    }

    template <class Fields>
    static bool
    isUpgrade(boost::beast::http::header<false, Fields> const& req)
    {
        if (req.version() < 11)
            return false;
        if (!boost::beast::http::token_list{req["Connection"]}.exists("upgrade"))
            return false;
        return true;
    }

    static std::string
    makePrefix(std::uint32_t id);

    /**
     * Account for bytes received from a peer under the given category.
     * @param cat The category to account the traffic under.
     * @param bytes The number of bytes received.
     */
    void
    reportInboundTraffic(TrafficCount::Category cat, std::size_t bytes);

    /**
     * Account for more bytes of a message already reported, received after it was handled.
     * @param cat The category the message was reported under.
     * @param bytes The number of bytes received.
     */
    void
    reportInboundBytes(TrafficCount::Category cat, std::size_t bytes);

    /**
     * Account for bytes sent to a peer under the given category.
     * @param cat The category to account the traffic under.
     * @param bytes The number of bytes sent.
     */
    void
    reportOutboundTraffic(TrafficCount::Category cat, std::size_t bytes);

    void
    incJqTransOverflow() override
    {
        ++jqTransOverflow_;
    }

    std::uint64_t
    getJqTransOverflow() const override
    {
        return jqTransOverflow_;
    }

    void
    incPeerDisconnect() override
    {
        ++peerDisconnects_;
    }

    std::uint64_t
    getPeerDisconnect() const override
    {
        return peerDisconnects_;
    }

    void
    incPeerDisconnectCharges() override
    {
        ++peerDisconnectsCharges_;
    }

    std::uint64_t
    getPeerDisconnectCharges() const override
    {
        return peerDisconnectsCharges_;
    }

    std::optional<std::uint32_t>
    networkID() const override
    {
        return setup_.networkID;
    }

    /**
     * Updates message count for validator/peer. Sends TMSquelch if the number
     * of messages for N peers reaches threshold T. A message is counted
     * if a peer receives the message for the first time and if
     * the message has been  relayed.
     * @param key Unique message's key
     * @param validator Validator's public key
     * @param peers Peers' id to update the slots for
     * @param type Received protocol message type
     */
    void
    updateSlotAndSquelch(
        UInt256 const& key,
        PublicKey const& validator,
        std::set<Peer::ID>&& peers,
        protocol::MessageType type);

    /**
     * Overload to reduce allocation in case of single peer
     */
    void
    updateSlotAndSquelch(
        UInt256 const& key,
        PublicKey const& validator,
        Peer::ID peer,
        protocol::MessageType type);

    /**
     * Updates the squelch slot for a copy of a relayed message known only by
     * its key. The slots look up the validator recorded when the message was
     * relayed. They count nothing when there is no record.
     *
     * @param key Unique message's key
     * @param peer Id of the peer the copy came from
     * @param type Received protocol message type
     */
    void
    updateSlotAndSquelch(UInt256 const& key, Peer::ID peer, protocol::MessageType type);

    /**
     * Called when the peer is deleted. If the peer was selected to be the
     * source of messages from the validator then squelched peers have to be
     * unsquelched. The removal runs as a task posted to the strand, never
     * inline, so it cannot run inside a slot handler.
     * @param id Peer's id
     */
    void
    deletePeer(Peer::ID id);

    json::Value
    txMetrics() const override
    {
        return txMetrics_.json();
    }

    /**
     * Add tx reduce-relay metrics.
     */
    template <typename... Args>
    void
    addTxMetrics(Args... args)
    {
        if (!strand_.running_in_this_thread())
            return post(strand_, [this, args...] { addTxMetrics(args...); });

        txMetrics_.addMetrics(args...);
    }

private:
    /**
     * Relay `tx`. The caller has already excluded pseudo-txs.
     */
    void
    relayChecked(
        UInt256 const& hash,
        protocol::TMTransaction const& tx,
        std::set<Peer::ID> const& toSkip);

    void
    squelch(PublicKey const& validator, Peer::ID const id, std::chrono::seconds squelchDuration)
        const override;

    void
    unsquelch(PublicKey const& validator, Peer::ID id) const override;

    /**
     * Runs work on the slots from the overlay strand. The strand serializes
     * this overlay's updates of its slots and their message records. Only the
     * readiness check runs off the strand.
     *
     * Does nothing until base squelching is ready. The work runs inline when
     * called on the strand. From anywhere else it is posted, never run inline,
     * so a peer's message handler does not run slot updates or the squelches
     * they send. So the work must own copies of its inputs. Posts run in the
     * order they were made.
     *
     * @param work Invocable with no arguments
     */
    template <class Work>
    void
    runOnSlotsStrand(Work&& work);

    /**
     * Builds the callback the slots run when a message comes from a peer that
     * this node squelched.
     *
     * @return A callback that counts one such message as squelch-ignored
     *     traffic.
     */
    std::function<void()>
    ignoredSquelchCallback();

    /**
     * Whether the server sends a TMSquelch that names `validator`: a uov
     * validator reference only while featureQuantumUOV is enabled in the last
     * validated ledger.
     */
    [[nodiscard]] bool
    maySquelch(PublicKey const& validator) const;

    std::shared_ptr<Writer>
    makeRedirectResponse(
        std::shared_ptr<peer_finder::Slot> const& slot,
        HttpRequestType const& request,
        AddressType remoteAddress);

    static std::shared_ptr<Writer>
    makeErrorResponse(
        std::shared_ptr<peer_finder::Slot> const& slot,
        HttpRequestType const& request,
        AddressType remoteAddress,
        std::string const& msg);

    /**
     * Handles crawl requests. Crawl returns information about the
     * node and its peers so crawlers can map the network.
     *
     * @return true if the request was handled.
     */
    bool
    processCrawl(HttpRequestType const& req, Handoff& handoff);

    /**
     * Handles validator list requests.
     * Using a /vl/<hex-encoded public key> URL, will retrieve the
     * latest validator list (or UNL) that this node has for that
     * public key, if the node trusts that public key.
     *
     * @return true if the request was handled.
     */
    bool
    processValidatorList(HttpRequestType const& req, Handoff& handoff);

    /**
     * Handles health requests. Health returns information about the
     * health of the node.
     *
     * @return true if the request was handled.
     */
    bool
    processHealth(HttpRequestType const& req, Handoff& handoff);

    /**
     * Handles non-peer protocol requests.
     *
     * @return true if the request was handled.
     */
    bool
    processRequest(HttpRequestType const& req, Handoff& handoff);

    /**
     * Returns information about peers on the overlay network.
     * Reported through the /crawl API
     * Controlled through the config section [crawl] overlay=[0|1]
     */
    json::Value
    getOverlayInfo() const;

    /**
     * Returns information about the local server.
     * Reported through the /crawl API
     * Controlled through the config section [crawl] server=[0|1]
     */
    json::Value
    getServerInfo();

    /**
     * Returns information about the local server's performance counters.
     * Reported through the /crawl API
     * Controlled through the config section [crawl] counts=[0|1]
     */
    json::Value
    getServerCounts();

    /**
     * Returns information about the local server's UNL.
     * Reported through the /crawl API
     * Controlled through the config section [crawl] unl=[0|1]
     */
    json::Value
    getUnlInfo();

    //--------------------------------------------------------------------------

    //
    // PropertyStream
    //

    void
    onWrite(beast::PropertyStream::Map& stream) override;

    //--------------------------------------------------------------------------

    void
    remove(Child& child);

    void
    stopChildren();

    void
    autoConnect();

    /**
     * Sends each activated peer the endpoints PeerFinder picked for it.
     */
    void
    sendEndpoints();

    /**
     * Send once a second transactions' hashes aggregated by peers.
     */
    void
    sendTxQueue() const;

    /**
     * Check if peers stopped relaying messages
     * and if slots stopped receiving messages from the validator
     */
    void
    deleteIdlePeers();

private:
    struct TrafficGauges
    {
        TrafficGauges(std::string const& name, beast::insight::Collector::Ptr const& collector)
            : name(name)
            , bytesIn(collector->makeGauge(name, "Bytes_In"))
            , bytesOut(collector->makeGauge(name, "Bytes_Out"))
            , messagesIn(collector->makeGauge(name, "Messages_In"))
            , messagesOut(collector->makeGauge(name, "Messages_Out"))
        {
        }
        std::string const name;
        beast::insight::Gauge bytesIn;
        beast::insight::Gauge bytesOut;
        beast::insight::Gauge messagesIn;
        beast::insight::Gauge messagesOut;
    };

    struct Stats
    {
        template <class Handler>
        Stats(
            Handler const& handler,
            beast::insight::Collector::Ptr const& collector,
            std::unordered_map<TrafficCount::Category, TrafficGauges>&& trafficGauges)
            : peerDisconnects(collector->makeGauge("Overlay", "Peer_Disconnects"))
            , trafficGauges(std::move(trafficGauges))
            , hook(collector->makeHook(handler))
        {
        }

        beast::insight::Gauge peerDisconnects;
        std::unordered_map<TrafficCount::Category, TrafficGauges> trafficGauges;
        beast::insight::Hook hook;
    };

    Stats stats_;
    std::mutex statsMutex_;

private:
    // Drains the manifest intake queue serially via onManifests, as a single
    // JtManifest job that processes a bounded batch per pass and re-arms if work
    // remains. See OverlayImpl.cpp for the batch/re-arm mechanism.
    void
    processManifestQueue();

    // Processes a single dequeued TMManifests message (apply and relay),
    // bounding untrusted work; requires a live peer.
    void
    onManifests(
        std::shared_ptr<protocol::TMManifests> const& m,
        std::shared_ptr<PeerImp> const& from);

    // Posts the single JtManifest drain job, preserving the invariant that
    // manifestJobRunning_ is true iff a drain job is pending/running. See
    // OverlayImpl.cpp for the shutdown/addJob-rejection handling.
    void
    armManifestDrainJob();

    void
    collectMetrics()
    {
        auto const counts = traffic_.getCounts();
        std::scoped_lock const lock(statsMutex_);
        XRPL_ASSERT(
            counts.size() == stats_.trafficGauges.size(),
            "xrpl::OverlayImpl::collect_metrics : counts size do match");

        for (auto const& [key, value] : counts)
        {
            auto const it = stats_.trafficGauges.find(key);
            if (it == stats_.trafficGauges.end())
                continue;

            auto const& gauge = it->second;

            XRPL_ASSERT(
                gauge.name == value.name,
                "xrpl::OverlayImpl::collect_metrics : gauge and counter "
                "match");

            gauge.bytesIn = value.bytesIn;
            gauge.bytesOut = value.bytesOut;
            gauge.messagesIn = value.messagesIn;
            gauge.messagesOut = value.messagesOut;
        }

        stats_.peerDisconnects = getPeerDisconnect();
    }
};

}  // namespace xrpl
