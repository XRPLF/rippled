#pragma once

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/ledger/detail/LedgerReplayMsgHandler.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerRequests.h>
#include <xrpld/overlay/Squelch.h>
#include <xrpld/overlay/detail/MessageRejection.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>
#include <xrpld/overlay/detail/Tuning.h>

#include <xrpl/basics/DecayingSample.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/basics/UptimeClock.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/WrappedSink.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/LoadEvent.h>
#include <xrpl/json/json_value.h>
#include <xrpl/peerfinder/Slot.h>
#include <xrpl/peerfinder/Types.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/resource/Tuning.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/shamap/SHAMapNodeID.h>

#include <boost/circular_buffer.hpp>
#include <boost/endian/conversion.hpp>
#include <boost/thread/shared_mutex.hpp>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl {

struct ValidatorBlobInfo;
class SHAMap;
class Rules;

namespace detail {

/**
 * Whether a proposal's node key and signature have a shape the rules accept: a secp256k1 key with a
 * 64 to 72 byte signature, or, with featureQuantumUOV, a uov validator reference with a 135 byte
 * signature.
 */
[[nodiscard]] bool
proposalKeyAndSignatureValid(Slice const& nodePubKey, Slice const& sig, Rules const& rules);

/**
 * Whether a TMSquelch names its validator by a key the rules accept: a public key, or a uov
 * validator reference while featureQuantumUOV is enabled.
 *
 * @param key The validatorPubKey of the message.
 * @param rules The rules of the last validated ledger.
 * @return false for any other bytes, a uov account reference included.
 */
[[nodiscard]] bool
squelchValidatorKeyValid(Slice const& key, Rules const& rules);

}  // namespace detail

class PeerImp : public Peer, public std::enable_shared_from_this<PeerImp>, public OverlayImpl::Child
{
public:
    /**
     * Whether the peer's view of the ledger converges or diverges from ours
     */
    enum class Tracking { Diverged, Unknown, Converged };

    /**
     * A request relayed to a peer: the requester's ID, the ledger or
     * transaction set hash, and the info type, which the reply repeats.
     */
    using RelayedRequest = std::tuple<Peer::ID, UInt256, protocol::TMLedgerInfoType>;

    /**
     * The balance relayed requests and their replies build up, measured as a
     * resource manager measures a peer's balance.
     */
    using RelayedBalance = DecayingSample<resource::kDecayWindowSeconds, Stopwatch>;

    static_assert(
        2 * tuning::kMaxRelayedBalance <= resource::kWarningThreshold,
        "kMaxRelayedBalance is at most half the balance at which a peer is warned");

private:
    using ClockType = std::chrono::steady_clock;
    using ErrorCode = boost::system::error_code;
    using SocketType = boost::asio::ip::tcp::socket;
    using MiddleType = boost::beast::tcp_stream;
    using StreamType = boost::beast::ssl_stream<MiddleType>;
    using AddressType = boost::asio::ip::address;
    using EndpointType = boost::asio::ip::tcp::endpoint;
    using WaitableTimer = boost::asio::basic_waitable_timer<std::chrono::steady_clock>;
    using Compressed = compression::Compressed;

    Application& app_;
    ID const id_;
    std::string fingerprint_;
    std::string prefix_;
    beast::WrappedSink sink_;
    beast::WrappedSink pSink_;
    beast::Journal const journal_;
    beast::Journal const pJournal_;
    std::unique_ptr<StreamType> streamPtr_;
    SocketType& socket_;
    StreamType& stream_;
    boost::asio::strand<boost::asio::executor> strand_;
    WaitableTimer timer_;

    // Updated at each stage of the connection process to reflect
    // the current conditions as closely as possible.
    beast::ip::Endpoint const remoteAddress_;

    // These are up here to prevent warnings about order of initializations
    //
    OverlayImpl& overlay_;
    bool const inbound_;

    // Protocol version to use for this link
    ProtocolVersion protocol_;

    std::atomic<Tracking> tracking_;
    ClockType::time_point trackingTime_;
    bool detaching_ = false;
    // Node public key of peer.
    PublicKey const publicKey_;
    std::string name_;
    std::shared_mutex mutable nameMutex_;

    // The indices of the smallest and largest ledgers this peer has available
    //
    LedgerIndex minLedger_ = 0;
    LedgerIndex maxLedger_ = 0;
    UInt256 closedLedgerHash_;
    UInt256 previousLedgerHash_;

    boost::circular_buffer<UInt256> recentLedgers_{128};
    boost::circular_buffer<UInt256> recentTxSets_{128};

    std::optional<std::chrono::milliseconds> latency_;
    std::optional<std::uint32_t> lastPingSeq_;
    ClockType::time_point lastPingTime_;
    ClockType::time_point const creationTime_;

    reduce_relay::Squelch<UptimeClock> squelch_;

    // Notes on thread locking:
    //
    // During an audit it was noted that some member variables that looked
    // like they need thread protection were not receiving it.  And, indeed,
    // that was correct.  But the multi-phase initialization of PeerImp
    // makes such an audit difficult.  A further audit suggests that the
    // locking is now protecting variables that don't need it.  We're
    // leaving that locking in place (for now) as a form of future proofing.
    //
    // Here are the variables that appear to need locking currently:
    //
    // o closedLedgerHash_
    // o previousLedgerHash_
    // o minLedger_
    // o maxLedger_
    // o recentLedgers_
    // o recentTxSets_
    // o trackingTime_
    // o latency_
    //
    // The following variables are being protected preemptively:
    //
    // o name_
    // o lastStatus_
    //
    // June 2019

    struct ChargeWithContext
    {
        resource::Charge fee = resource::kFeeTrivialPeer;
        std::string context{};  // NOLINT(readability-redundant-member-init)

        /**
         * Raises the charge to `f` if that is higher than the charge so far.
         *
         * @param f The charge.
         * @param add Why it was made.
         */
        void
        raiseTo(resource::Charge f, std::string const& add)
        {
            if (f > fee)
                update(f, add);
        }

        void
        update(resource::Charge f, std::string const& add)
        {
            XRPL_ASSERT(f >= fee, "xrpl::PeerImp::ChargeWithContext::update : fee increases");
            fee = f;
            if (!context.empty())
            {
                context += ' ';
            }
            context += add;
        }
    };

    std::mutex mutable recentLock_;
    protocol::TMStatusChange lastStatus_;
    resource::Consumer usage_;
    ChargeWithContext fee_;

    // The size of the message being handled as it arrived, uncompressed and with its header,
    // fields its parse discarded included, or 0 between messages. Set by onMessageBegin, cleared by
    // onMessageEnd, and read only on the strand.
    std::size_t inboundMessageBytes_{};

    // One-shot guard so concurrent JobQueue workers cannot double-count
    // the per-connection peer-disconnect-by-charge metric (and cannot
    // post duplicate fail() calls) when several queued requests cross
    // kDropThreshold before the first fail() lands on the strand.
    std::atomic<bool> chargeDisconnectFired_{false};

    // Transaction set data jobs queued for this peer's messages and not yet finished.
    std::atomic<std::int32_t> txSetDataJobs_;

    std::shared_ptr<peer_finder::Slot> const slot_;

protected:
    boost::beast::multi_buffer readBuffer_{tuning::kMaxReadBufferBytes};

private:
    // Bytes still to arrive of a frame handled from its header, dropped as they do. Used only on
    // the strand.
    std::size_t skipBytes_{};

    HttpRequestType request_;
    HttpResponseType response_;
    boost::beast::http::fields const& headers_;
    std::queue<std::shared_ptr<Message>> sendQueue_;
    // The number of messages in `sendQueue_`, readable off the strand.
    std::atomic<std::size_t> sendQueueCount_;
    // The uncompressed bytes of `sendQueue_` and of sends still waiting for the strand, readable
    // off the strand. A message keeps its uncompressed buffer even when a compressed copy is sent.
    std::atomic<std::size_t> sendQueueBytes_;
    bool gracefulClose_ = false;
    int largeSendq_ = 0;
    std::unique_ptr<LoadEvent> loadEvent_;
    // The highest sequence of each PublisherList that has
    // been sent to or received from this peer.
    HashMap<PublicKey, std::size_t> publisherListSequences_;

    Compressed compressionEnabled_ = Compressed::Off;

    // Queue of transactions' hashes that have not been
    // relayed. The hashes are sent once a second to a peer
    // and the peer requests missing transactions from the node.
    HashSet<UInt256> txQueue_;

    // The objects and fetch packs this peer was asked for, so its reply holding them is accepted.
    PeerRequests<ObjectRequest> objectRequests_{stopwatch()};

    // The ledger and transaction set requests relayed to this peer on others' behalf.
    PeerRequests<RelayedRequest> relayedRequests_{stopwatch()};

    // What this peer charges for the requests relayed to it and their replies, as its resource
    // manager measures the balance they build up.
    mutable Mutex<RelayedBalance> relayedBalance_{RelayedBalance{stopwatch().now()}};

    // What this node charges this peer for the requests it relays here and their replies, as this
    // node's resource manager measures the balance they build up.
    mutable Mutex<RelayedBalance> servedRelayedBalance_{RelayedBalance{stopwatch().now()}};

    // The ledgers whose data this peer was asked for.
    PeerRequests<UInt256> ledgerDataRequests_{stopwatch()};

    // The transaction sets whose nodes this peer was asked for.
    PeerRequests<UInt256> txSetRequests_{stopwatch()};

    // true if tx reduce-relay feature is enabled on the peer.
    bool txReduceRelayEnabled_ = false;

    bool ledgerReplayEnabled_ = false;
    LedgerReplayMsgHandler ledgerReplayMsgHandler_;

    friend class OverlayImpl;

    class Metrics
    {
    public:
        Metrics() = default;
        Metrics(Metrics const&) = delete;
        Metrics&
        operator=(Metrics const&) = delete;
        Metrics(Metrics&&) = delete;
        Metrics&
        operator=(Metrics&&) = delete;

        void
        addMessage(std::uint64_t bytes);
        std::uint64_t
        averageBytes() const;
        std::uint64_t
        totalBytes() const;

    private:
        std::shared_mutex mutable mutex_;
        boost::circular_buffer<std::uint64_t> rollingAvg_{30, 0ull};
        ClockType::time_point intervalStart_{ClockType::now()};
        std::uint64_t totalBytes_{0};
        std::uint64_t accumBytes_{0};
        std::uint64_t rollingAvgBytes_{0};
    };

    struct
    {
        Metrics sent;
        Metrics recv;
    } metrics_;

public:
    PeerImp(PeerImp const&) = delete;
    PeerImp&
    operator=(PeerImp const&) = delete;

    /**
     * Create an active incoming peer from an established ssl connection.
     */
    PeerImp(
        Application& app,
        ID id,
        std::shared_ptr<peer_finder::Slot> const& slot,
        HttpRequestType&& request,
        PublicKey const& publicKey,
        ProtocolVersion protocol,
        resource::Consumer consumer,
        std::unique_ptr<StreamType>&& streamPtr,
        OverlayImpl& overlay);

    /**
     * Create outgoing, handshaked peer.
     */
    // VFALCO legacyPublicKey should be implied by the Slot
    template <class Buffers>
    PeerImp(
        Application& app,
        std::unique_ptr<StreamType>&& streamPtr,
        Buffers const& buffers,
        std::shared_ptr<peer_finder::Slot>&& slot,
        HttpResponseType&& response,
        resource::Consumer usage,
        PublicKey const& publicKey,
        ProtocolVersion protocol,
        ID id,
        OverlayImpl& overlay);

    ~PeerImp() override;

    beast::Journal const&
    pJournal() const
    {
        return pJournal_;
    }

    std::shared_ptr<peer_finder::Slot> const&
    slot()
    {
        return slot_;
    }

    // Work-around for calling shared_from_this in constructors
    virtual void
    run();

    // Called when Overlay gets a stop request.
    void
    stop() override;

    //
    // Network
    //

    /**
     * Queue a message to send. A message too large to frame is dropped. A peer whose queue
     * would still pass tuning::kMaxSendQueueBytes once the strand runs is failed, unless the
     * message would not be queued anyway (see discarded()). Safe to call from any thread.
     *
     * @param m The message.
     */
    void
    send(std::shared_ptr<Message> const& m) override;

    /**
     * Queue a message this node passes on from another peer. It is dropped, and the peer kept, if
     * the queue is at tuning::kDropSendQueueBytes, so relayed messages alone never take the queue
     * to tuning::kMaxSendQueueBytes. A message too large to frame is dropped. Safe to call from
     * any thread.
     *
     * @param m The message.
     * @return Whether the message was queued.
     */
    [[nodiscard]] bool
    sendRelayed(std::shared_ptr<Message> const& m) override;

    /**
     * Whether the queue is at `tuning::kDropSendQueue` messages or `tuning::kDropSendQueueBytes`
     * bytes. Safe to call from any thread.
     */
    [[nodiscard]] bool
    isSendQueueBusy() const override;

    /**
     * Whether the queue is at `tuning::kDropSendQueueBytes` bytes. Safe to call from any thread.
     */
    [[nodiscard]] bool
    isSendQueueOverBytes() const override;

    /**
     * Send aggregated transactions' hashes
     */
    void
    sendTxQueue() override;

    /**
     * Add transaction's hash to the transactions' hashes queue
     * @param hash transaction's hash
     */
    void
    addTxQueue(UInt256 const& hash) override;

    /**
     * Remove transaction's hash from the transactions' hashes queue
     * @param hash transaction's hash
     */
    void
    removeTxQueue(UInt256 const& hash) override;

    /**
     * Send a set of PeerFinder endpoints as a protocol message.
     */
    template <class FwdIt>
    void
    sendEndpoints(FwdIt first, FwdIt last)
        requires(
            std::is_same_v< //
                typename std::iterator_traits<FwdIt>::value_type,
                peer_finder::Endpoint>);

    beast::ip::Endpoint
    getRemoteAddress() const override
    {
        return remoteAddress_;
    }

    void
    charge(resource::Charge const& fee, std::string const& context) override;

    //
    // Identity
    //

    Peer::ID
    id() const override
    {
        return id_;
    }

    /**
     * Returns `true` if this connection will publicly share its IP address.
     */
    bool
    crawl() const;

    bool
    cluster() const override;

    /**
     * Check if the peer is tracking
     * @param validationSeq The ledger sequence of a recently-validated ledger
     */
    void
    checkTracking(std::uint32_t validationSeq);

    void
    checkTracking(std::uint32_t seq1, std::uint32_t seq2);

    PublicKey const&
    getNodePublic() const override
    {
        return publicKey_;
    }

    /**
     * Return the version of xrpld that the peer is running, if reported.
     */
    std::string
    getVersion() const;

    // Return the connection elapsed time.
    ClockType::duration
    uptime() const
    {
        return ClockType::now() - creationTime_;
    }

    json::Value
    json() override;

    bool
    supportsFeature(ProtocolFeature f) const override;

    std::optional<std::size_t>
    publisherListSequence(PublicKey const& pubKey) const override
    {
        std::scoped_lock const sl(recentLock_);

        auto const iter = publisherListSequences_.find(pubKey);
        if (iter != publisherListSequences_.end())
            return iter->second;
        return {};
    }

    void
    setPublisherListSequence(PublicKey const& pubKey, std::size_t const seq) override
    {
        std::scoped_lock const sl(recentLock_);

        publisherListSequences_[pubKey] = seq;
    }

    //
    // Ledger
    //

    UInt256
    getClosedLedgerHash() const override
    {
        std::scoped_lock const sl{recentLock_};
        return closedLedgerHash_;
    }

    bool
    hasLedger(UInt256 const& hash, std::uint32_t seq) const override;

    void
    ledgerRange(std::uint32_t& minSeq, std::uint32_t& maxSeq) const override;

    bool
    hasTxSet(UInt256 const& hash) const override;

    void
    cycleStatus() override;

    bool
    hasRange(std::uint32_t uMin, std::uint32_t uMax) override;

    void
    addObjectRequests(std::span<ObjectRequest const> requests) override;

    void
    addLedgerDataRequest(UInt256 const& ledgerHash) override;

    [[nodiscard]] PeerRequests<UInt256>::Answer
    takeLedgerDataRequest(UInt256 const& ledgerHash) override;

    void
    addTxSetRequest(UInt256 const& setHash) override;

    [[nodiscard]] PeerRequests<UInt256>::Answer
    takeTxSetRequest(UInt256 const& setHash) override;

    /**
     * Records a request relayed to this peer, so its reply is passed back to
     * the requester, and what this peer charges for it. Refused unless
     * `hasRelayedRequestRoom`.
     *
     * @param request The requester, and what it asks for.
     * @param fee What this peer charges for the request.
     * @return Whether it was recorded, and so may be relayed.
     */
    [[nodiscard]] bool
    addRelayedRequest(RelayedRequest const& request, resource::Charge const& fee);

    /**
     * Whether a request from `requester` may be relayed to this peer, by
     * `hasRelayedBalanceRoom`.
     *
     * @param requester The peer whose request would be relayed.
     * @return Whether its request may be relayed to this peer.
     */
    [[nodiscard]] bool
    hasRelayedRequestRoom(Peer::ID requester) const;

    // Called to determine our priority for querying
    int
    getScore(bool haveItem) const override;

    bool
    isHighLatency() const override;

    void
    fail(std::string const& reason);

    bool
    compressionEnabled() const override
    {
        return compressionEnabled_ == Compressed::On;
    }

    /**
     * Largest TMManifests message this node accepts, in bytes: develop's bound
     * from the configured counts while QuantumUOV is not enabled in the last
     * validated ledger, and @ref kMaxManifestsMessageBytes once it is.
     *
     * Read by invokeProtocolMessage to drop oversized messages from their
     * header. Not part of the Peer interface: the message handler is a
     * template parameter, so only PeerImp needs to provide this.
     */
    [[nodiscard]] std::size_t
    maxManifestsMessageSize() const;

    bool
    txReduceRelayEnabled() const override
    {
        return txReduceRelayEnabled_;
    }

private:
    /**
     * Reserve `bytes` on the send queue in one atomic step, so concurrent senders cannot all pass
     * the check.
     *
     * @tparam Refused A callable taking the bytes already reserved and returning whether to refuse.
     * @param bytes The size of the message being queued.
     * @param refused Given the bytes already reserved, whether to refuse the reservation.
     * @return Whether the bytes were reserved.
     */
    template <class Refused>
    [[nodiscard]] bool
    reserveSendQueueBytesUnless(std::size_t bytes, Refused const& refused);

    /**
     * Reserve `bytes` of a relayed message on the send queue, unless the queue is already at
     * `tuning::kDropSendQueueBytes`.
     *
     * @param bytes The size of the message being queued.
     * @return Whether the bytes were reserved.
     */
    [[nodiscard]] bool
    reserveRelayedSendQueueBytes(std::size_t bytes);

    /**
     * Whether `m` is too large to frame, logging it if so.
     *
     * @param m The message.
     * @return Whether it is too large to frame.
     */
    [[nodiscard]] bool
    droppedOversized(Message const& m) const;

    /**
     * Whether `m` is not to be queued: the peer is closing, or `m` is from a validator squelched
     * for this peer, which is reported as suppressed traffic. Must run on the strand.
     *
     * @param m The message about to be queued.
     * @return Whether it is not to be queued.
     */
    [[nodiscard]] bool
    discarded(Message& m);

    /**
     * Queue `m`, whose bytes are already reserved, on the strand; a message not queued gives its
     * bytes back.
     *
     * @param m The message.
     */
    void
    enqueue(std::shared_ptr<Message> const& m);

    void
    close();

    void
    fail(std::string const& name, ErrorCode ec);

    /**
     * Reports a failure and closes the connection from a context that must not throw.
     *
     * Logging, closing, and the instrumentation hit all run inside a catch-all, so an allocation
     * failure while reporting degrades to a bare socket close instead of escaping the caller.
     *
     * @param name Name of the operation that failed.
     * @param what Description of the failure.
     */
    void
    failNoThrow(std::string_view name, std::string_view what) noexcept;

    void
    gracefulClose();

    /**
     * Arms the peer timer, unless this peer is closed: close() cannot cancel a wait armed after
     * it, and the wait holds this peer alive until it fires.
     */
    void
    setTimer();

    void
    cancelTimer() noexcept;

    static std::string
    makePrefix(std::string const& fingerprint);

    // Called when SSL shutdown completes
    void
    onShutdown(ErrorCode ec);

    /**
     * Writes the handshake response to an inbound peer, then activates it and starts the
     * protocol. Must run on the strand.
     */
    void
    doAccept();

    std::string
    name() const;

    std::string
    domain() const;

    //
    // protocol message loop
    //

    // Starts the protocol message loop
    void
    doProtocolStart();

    // Called when protocol messages bytes are sent
    void
    onWriteMessage(ErrorCode ec, std::size_t bytesTransferred);

    /**
     * Called from onMessage(TMTransaction(s)).
     * @param m Transaction protocol message
     * @param eraseTxQueue is true when called from onMessage(TMTransaction)
     * and is false when called from onMessage(TMTransactions). If true then
     * the transaction hash is erased from txQueue_. Don't need to erase from
     * the queue when called from onMessage(TMTransactions) because this
     * message is a response to the missing transactions request and the queue
     * would not have any of these transactions.
     * @param batch is false when called from onMessage(TMTransaction)
     * and is true when called from onMessage(TMTransactions). If true, then the
     * transaction is part of a batch, and should not be charged an extra fee.
     */
    void
    handleTransaction(
        std::shared_ptr<protocol::TMTransaction> const& m,
        bool eraseTxQueue,
        bool batch);

    /**
     * Handle protocol message with hashes of transactions that have not
     * been relayed by an upstream node down to its peers - request
     * transactions, which have not been relayed to this peer. A hash
     * announced more than once is requested once.
     * @param m protocol message with transactions' hashes
     */
    void
    handleHaveTransactions(std::shared_ptr<protocol::TMHaveTransactions> const& m);

    std::string const&
    fingerprint() const override
    {
        return fingerprint_;
    }

    std::string const&
    prefix() const
    {
        return prefix_;
    }

public:
    //--------------------------------------------------------------------------
    //
    // ProtocolStream
    //
    //--------------------------------------------------------------------------

    /**
     * Accounts for a frame whose type the dispatch switch does not handle.
     *
     * @param type The message type read from the header.
     * @param size The payload bytes received with the header; consumeFrames counts the rest.
     */
    void
    onMessageUnknown(std::uint16_t type, std::size_t size);

    /**
     * Account for a message dropped before it was parsed (see MessageRejection and MessageLimits).
     * The sender is charged kFeeInvalidData for too many entries, an entry too small, or too many
     * unknown or repeated singular fields (a TMGetObjectByHash over its cap more),
     * kFeeUselessData for an oversized message or one from outside the cluster, and kFeeTrivialPeer
     * for a TMManifests over this node's configured size. A validation, proposal, ledger request or
     * ledger data, which older releases relay as received, is charged kFeeTrivialPeer for any
     * reason. The connection is kept unless the charge drops it.
     *
     * @param type The message type read from the header.
     * @param size The payload bytes received with the header, which are counted (consumeFrames
     *        counts the rest), and the wire and uncompressed sizes the header declares, which are
     *        logged.
     * @param reason Why it was dropped.
     */
    void
    onMessageRejected(std::uint16_t type, RejectedSize const& size, MessageRejection reason);

    void
    onMessageBegin(
        std::uint16_t type,
        std::shared_ptr<::google::protobuf::Message> const& m,
        std::size_t size,
        std::size_t uncompressedSize,
        bool isCompressed);

    /**
     * Applies the charge built up while handling a message, and clears the size onMessageBegin set.
     *
     * @param type The message's type.
     * @param m The message.
     */
    void
    onMessageEnd(std::uint16_t type, std::shared_ptr<::google::protobuf::Message> const& m);

    void
    onMessage(std::shared_ptr<protocol::TMManifests> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMPing> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMCluster> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMEndpoints> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMTransaction> const& m);
    /**
     * Validate a ledger or transaction-set request and queue a job to answer it.
     */
    void
    onMessage(std::shared_ptr<protocol::TMGetLedger> const& m);
    /**
     * Handles ledger data. A reply to a request this node relayed for another peer is passed on
     * to that peer; any other goes to the ledger or transaction set being acquired.
     *
     * @param m The message.
     */
    void
    onMessage(std::shared_ptr<protocol::TMLedgerData> const& m);
    /**
     * Handle a consensus proposal.
     * @param m protocol message with the proposal
     */
    void
    onMessage(std::shared_ptr<protocol::TMProposeSet> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMStatusChange> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMHaveTransactionSet> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMValidatorListCollection> const& m);

    /**
     * Handles a validation from this peer.
     *
     * A copy of bytes already received is handled without a parse. A new
     * validation is parsed. Then it is checked for being current. Then
     * queueValidation queues it or drops it.
     *
     * @param packet The validation received
     */
    void
    onMessage(std::shared_ptr<protocol::TMValidation> const& packet);

    /**
     * Handles a TMGetObjectByHash. A query is served from a job. A reply is
     * accepted only for what was asked of this peer: a fetch pack for the
     * ledger its request named, awaited for tuning::kFetchPackRequestTimeout;
     * any other reply for each object asked for, once, awaited for
     * PeerRequests::kTimeout. A reply up to one more timeout late is dropped
     * and charged as useless data; any other reply not asked for is dropped and
     * charged by its size. A message holding more objects than it may is
     * rejected and charged more than one at the limit.
     *
     * @param m The message.
     */
    void
    onMessage(std::shared_ptr<protocol::TMGetObjectByHash> const& m);

    void
    onMessage(std::shared_ptr<protocol::TMHaveTransactions> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMTransactions> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMSquelch> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMProofPathRequest> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMProofPathResponse> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMReplayDeltaRequest> const& m);
    void
    onMessage(std::shared_ptr<protocol::TMReplayDeltaResponse> const& m);

private:
    //--------------------------------------------------------------------------
    // lockedRecentLock is passed as a reminder to callers that recentLock_
    // must be locked.
    void
    addLedger(UInt256 const& hash, std::scoped_lock<std::mutex> const& lockedRecentLock);

    /**
     * Rejects, and charges for, a TMGetObjectByHash holding more than `limit`
     * objects.
     *
     * @param message The message.
     * @param limit The most objects it may hold.
     * @return Whether it was rejected.
     */
    bool
    rejectOversized(protocol::TMGetObjectByHash const& message, std::size_t limit);

    /**
     * Handles a fetch pack, stored only if this peer was asked for the ledger it names and only for
     * ledgers this node lacks. It is charged by the size it arrived with, less the objects of a
     * size the cache takes; a late one also as useless data and stores nothing; one never asked
     * for, also as unrequested and by its whole size; one with too many objects, by its object
     * count or its whole size, whichever is more.
     *
     * @param pack The fetch pack.
     */
    void
    onFetchPackReply(protocol::TMGetObjectByHash const& pack);

    /**
     * Handles a reply to a by-hash query. Only objects this peer was asked for are kept, each once.
     * An object too large to cache is dropped and its request stays awaited. The reply is charged
     * by the size it arrived with, less the data of the objects that answer a request, and for the
     * objects without a usable hash or never asked for.
     *
     * @param reply The reply.
     */
    void
    onObjectReply(protocol::TMGetObjectByHash const& reply);

    /**
     * Charges for the part of a reply that answers no awaited request: as useless data if any of
     * it answers a late one, and otherwise as unrequested data.
     *
     * @param late Whether any of it answers a request whose timeout ran out.
     * @param entries How many of its entries answer no request.
     * @param what What the reply is, for the charge's reason.
     */
    void
    chargeUnawaited(bool late, std::int32_t entries, std::string const& what);

    /**
     * The size a message arrived with, uncompressed and with its header, counting fields its
     * parse discarded, as set by onMessageBegin and cleared by onMessageEnd. Must run while
     * handling it. Never less than its parsed size: the parse drops unknown fields, and the
     * messages measured (TMGetObjectByHash, TMLedgerData) have no repeated scalar field whose
     * encoding could grow. A message handled without onMessageBegin, as in tests, is measured by
     * its parsed size.
     *
     * @param m The message being handled.
     * @return Its size in bytes.
     */
    [[nodiscard]] std::size_t
    inboundBytes(::google::protobuf::Message const& m) const;

    /**
     * Charges `bytes` of a message this node does not use by their size, if that costs more than
     * the charge already raised. Up to tuning::kFreeReplyBytes is free, so an honest reply's
     * framing costs nothing.
     *
     * @param bytes The unused bytes.
     * @param reason The charge's reason.
     */
    void
    chargeUnusedBytes(std::size_t bytes, std::string_view reason);

    /**
     * Charges for ledger data that answers no awaited request, which is
     * dropped, as useless data. Unrequested data is also charged by its size,
     * as replies are, if that costs more.
     *
     * @param late Whether it answers a request whose timeout ran out.
     * @param bytes The size of the data as it arrived, uncompressed.
     * @param what What the reply is, for the charge's reason.
     */
    void
    chargeUnawaitedLedgerData(bool late, std::size_t bytes, std::string const& what);

    /**
     * Whether another request from `requester` may be relayed to this peer:
     * the balance relayed requests have built up here, with each reply still
     * to come counted as a full-size reply, is under
     * `tuning::kMaxRelayedBalance`, and `requester`'s requests await fewer
     * than `tuning::kMaxRelayedRepliesPerRequester` replies.
     *
     * Call with `relayedBalance_` held, so no request is recorded meanwhile.
     *
     * @param balance The balance their requests and arrived replies built up.
     * @param requester The peer whose request would be relayed.
     * @return Whether its request may be relayed to this peer.
     */
    [[nodiscard]] bool
    hasRelayedBalanceRoom(std::int64_t balance, Peer::ID requester) const;

    /**
     * Queues a job, counting it in this peer's `jobs` member until it has run.
     * The job does not keep this peer alive: once the peer is gone, it does
     * nothing, and the count went with the peer.
     *
     * @param jobs The member that counts this peer's jobs of its kind queued or running.
     * @param type The job type.
     * @param name The job name.
     * @param handler What the job runs, given this peer.
     */
    template <class Handler>
    void
    addCountedJob(
        std::atomic<std::int32_t> PeerImp::* jobs,
        JobType type,
        std::string const& name,
        Handler&& handler);

    void
    onValidatorListMessage(
        std::string const& messageType,
        std::string const& manifest,
        std::uint32_t version,
        std::vector<ValidatorBlobInfo> const& blobs);

    void
    checkTransaction(
        HashRouterFlags flags,
        bool checkSignature,
        std::shared_ptr<STTx const> const& stx,
        bool batch);

    void
    checkPropose(
        bool isTrusted,
        std::shared_ptr<protocol::TMProposeSet> const& packet,
        RCLCxPeerPos peerPos);

    /**
     * Checks a validation's signature, then hands it to NetworkOPs.
     *
     * On a bad signature, flags the key as bad and charges this peer. Copies
     * found later are then charged without a second check. Otherwise, relays
     * the message when NetworkOPs accepts the validation or this peer is in
     * the cluster, and updates the squelch slots with the peers that already
     * sent it.
     *
     * @param val The validation, already found current
     * @param key Key of the message's bytes, from validationUniqueId
     * @param packet The message, relayed as received
     */
    void
    checkValidation(
        std::shared_ptr<STValidation> const& val,
        UInt256 const& key,
        std::shared_ptr<protocol::TMValidation> const& packet);

    /**
     * Returns the uov key form that a validation or proposal key names.
     *
     * Looks in the current manifests this server holds. On a miss under
     * OnChainManifests, ManifestLookup adds a job that applies the manifests
     * the last validated ledger stores for trusted validators, so a later
     * message finds the key. Reads no ledger entry itself.
     *
     * @param pk The key of the validation or proposal
     * @return The key form; null when `pk` is not a validator reference or no
     *     current manifest names it.
     */
    std::shared_ptr<Blob const>
    validatorKeyForm(PublicKey const& pk);

    /**
     * Handles a validation whose bytes this node has already received.
     *
     * A copy of bytes already found not to parse, or to have a bad signature,
     * is charged as invalid data. Any other copy is counted as a duplicate. It
     * also goes to the squelch slots when it arrives less than
     * reduce_relay::kIdled after this node relayed the validation.
     *
     * @param packet The copy received
     * @param key Key of the copy's bytes, from validationUniqueId
     * @param relayed When this node relayed the validation, if it has
     */
    void
    onDuplicateValidation(
        protocol::TMValidation const& packet,
        UInt256 const& key,
        std::optional<Stopwatch::time_point> const& relayed);

    /**
     * A validation deserialized from a peer, with its signer's trust status.
     */
    struct ParsedValidation
    {
        std::shared_ptr<STValidation> validation;

        /**
         * The signer's master key if the signer is trusted, unset otherwise.
         */
        std::optional<PublicKey> trustedMaster;
    };

    /**
     * Deserializes a validation without checking its signature.
     *
     * Each call first logs one line at trace. So a test can count the parses.
     * When the bytes do not parse, it flags their key as bad. It also charges
     * this peer. Copies found later are then charged without a second parse.
     *
     * The signer's trust status and node id come from the same trusted key
     * lookup, so they always agree.
     *
     * @param packet The message received
     * @param key Key of the message's bytes, from validationUniqueId
     * @return The validation and its signer's trust status, or nothing if the
     *         bytes do not parse.
     */
    std::optional<ParsedValidation>
    deserializeValidation(protocol::TMValidation const& packet, UInt256 const& key);

    /**
     * Queues the signature check of a new, current validation.
     *
     * An untrusted validation is counted first. It is then dropped if the
     * operator drops untrusted validations, if this peer has diverged, or
     * under local load.
     *
     * @param val The validation
     * @param isTrusted Whether the validation's signer is trusted
     * @param key Key of the message's bytes, from validationUniqueId
     * @param packet The message. The signature check may relay it.
     */
    void
    queueValidation(
        std::shared_ptr<STValidation> const& val,
        bool isTrusted,
        UInt256 const& key,
        std::shared_ptr<protocol::TMValidation> const& packet);

    void
    sendLedgerBase(std::shared_ptr<Ledger const> const& ledger, protocol::TMLedgerData& ledgerData);

    std::shared_ptr<Ledger const>
    getLedger(std::shared_ptr<protocol::TMGetLedger> const& m);

    std::shared_ptr<SHAMap const>
    getTxSet(std::shared_ptr<protocol::TMGetLedger> const& m) const;

protected:
    /**
     * Answer a request from the ledger or transaction set it names, or relay it to a peer that has
     * it. Nodes stop at kHardMaxReplyNodes or about kSoftMaxReplyBytes of node data. Does nothing
     * while the send queue is busy (for a transaction set candidate, only by bytes).
     */
    void
    processLedgerRequest(
        std::shared_ptr<protocol::TMGetLedger> const& m,
        std::vector<SHAMapNodeID> nodeIDs);

    /**
     * Process a generic-query TMGetObjectByHash message.
     *
     * Dispatched from `onMessage(TMGetObjectByHash)` to the JobQueue
     * (`JtLedgerReq`) so synchronous NodeStore lookups do not block the
     * peer's I/O strand. Does nothing while the send queue is busy. Caps
     * iteration at `tuning::kHardMaxReplyNodes` regardless of hit/miss
     * outcome, serves a repeated hash once, and stops taking objects once the
     * reply reaches `tuning::kSoftMaxReplyBytes`. After the loop, charges for
     * repeated hashes once per message, per object via
     * `computeGetObjectByHashFee()`, and by size via `sendChargedReply()`.
     *
     * @param m The protocol message containing requested object hashes.
     */
    void
    processGetObjectByHash(std::shared_ptr<protocol::TMGetObjectByHash> const& m);

    /**
     * Process peer's request to send missing transactions. The request is
     * sent in response to TMHaveTransactions.
     *
     * Dispatched from `onMessage(TMGetObjectByHash)` to the JobQueue
     * (`JtRequestedTxn`).
     *
     * Serves a repeated hash once and charges for repeats once per message,
     * stops taking transactions once the reply reaches
     * `tuning::kSoftMaxReplyBytes`, and charges the reply by its size via
     * `sendChargedReply()`.
     *
     * @param packet protocol message containing missing transactions' hashes.
     */
    void
    doTransactions(std::shared_ptr<protocol::TMGetObjectByHash> const& packet);

    /**
     * Queue a job to build the fetch pack a peer asked for, unless this node is too busy. The job
     * does nothing if the peer's send queue is busy by the time it runs.
     *
     * @param packet The fetch pack request.
     */
    void
    doFetchPack(std::shared_ptr<protocol::TMGetObjectByHash> const& packet);

    /**
     * Compute the per-message resource charge for a TMGetObjectByHash
     * request based on how much work was actually performed.
     *
     * The charge has three components on top of the base
     * `resource::kFeeModerateBurdenPeer`:
     *   - per-hit lookup cost (cheap; usually served from cache)
     *   - per-miss lookup cost (expensive node store seeks)
     *   - request-size band surcharge (escalates abusive batch sizes)
     *
     * The first `tuning::kFreeObjectsPerRequest` objects are free so
     * that legitimate `InboundLedger::getNeededHashes()` traffic
     * (at most 8 objects) is unaffected.
     *
     * @param requested Number of objects requested by the message. This
     *                  value is used for request-size pricing and may
     *                  exceed `tuning::kHardMaxReplyNodes` when this
     *                  helper is called directly, even though processing
     *                  caps the iterations to `tuning::kHardMaxReplyNodes`.
     * @param found     Number of objects successfully returned in the
     *                  reply.
     * @return A `resource::Charge` whose cost reflects the work performed.
     */
    static resource::Charge
    computeGetObjectByHashFee(int const requested, int const found);

    /**
     * The charge for a TMGetObjectByHash holding more objects than it may: the
     * per-object charge for a message of `limit` objects, plus invalid data.
     * So holding more objects never costs less than holding `limit`.
     *
     * @param query Whether the message is a request. A request is priced as if
     *              none of its objects were found, the most it can cost.
     * @param limit The most objects the message may hold.
     * @return The charge.
     */
    static resource::Charge
    computeOversizedGetObjectByHashFee(bool query, std::size_t limit);

    /**
     * Compute the charge for a reply from its size.
     *
     * Replies of up to `tuning::kFreeReplyBytes` are free; each further
     * `tuning::kReplyBytesPerUnit` bytes, or part of them, cost one unit.
     *
     * @param replyBytes The size of the reply.
     * @return The charge for the reply.
     */
    static resource::Charge
    computeReplyBytesFee(std::size_t replyBytes);

    /**
     * Compute the least a relayed TMGetLedger request is charged.
     *
     * @param nodeIds How many node IDs the request lists, up to
     *        `tuning::kSoftMaxReplyNodes`.
     * @return The charge for the request, before its reply.
     */
    static resource::Charge
    computeRelayedRequestFee(std::size_t nodeIds);

    /**
     * Records the charge for a request this peer relays here, unless
     * `hasRelayedAllowance` is false. A relay keeps its own requests under
     * that, so past it a request is dropped rather than charged, and a relay
     * pays only the per-message charge for the requests it passes on past it.
     *
     * @param fee What the request is charged.
     * @return Whether the request may be served.
     */
    [[nodiscard]] bool
    admitRelayedRequest(resource::Charge const& fee);

    /**
     * Whether the requests this peer relays here and their replies have built
     * up less than `tuning::kMaxRelayedBalance` here. A relayed request
     * admitted while earlier replies were queued is checked again before it
     * is served.
     *
     * @return Whether another request this peer relays may be served.
     */
    [[nodiscard]] bool
    hasRelayedAllowance() const;

    /**
     * Send a reply, first charging for it by its size if it is large enough to
     * be charged.
     *
     * Used for TMGetLedger replies and TMGetObjectByHash replies of objects or
     * transactions, since their other charges do not see the reply's size.
     * Fetch packs are not charged by size.
     *
     * @param reply The reply.
     * @param context Why the charge was made.
     * @return What the reply was charged.
     */
    resource::Charge
    sendChargedReply(std::shared_ptr<Message> const& reply, std::string_view context);

    /**
     * Reserve `bytes` on the send queue, unless the queue would then hold more than
     * `tuning::kMaxSendQueueBytes`.
     *
     * @param bytes The size of the message being queued.
     * @return Whether the bytes were reserved.
     */
    [[nodiscard]] bool
    reserveSendQueueBytes(std::size_t bytes);

    /**
     * Pings the peer, or fails it, when the timer expires, and re-arms the
     * timer while the peer stays open. Must run on the strand.
     *
     * @param ec The timer wait's result.
     */
    void
    onTimer(boost::system::error_code const& ec);

    /**
     * @return The strand this peer's I/O and timer run on.
     */
    [[nodiscard]] boost::asio::strand<boost::asio::executor> const&
    strand() const
    {
        return strand_;
    }

    /**
     * How long a reply to a request of the given type is awaited: a fetch
     * pack for tuning::kFetchPackRequestTimeout, anything else for
     * PeerRequests::kTimeout.
     *
     * @param type What the request asks for.
     * @return The timeout.
     */
    static std::chrono::seconds
    objectRequestTimeout(protocol::TMGetObjectByHash::ObjectType type);

    /**
     * Consumes one request for each of `requests` that this peer was asked for, as
     * PeerRequests::takeEach does. Overridable so a test subclass can make a reply late without
     * waiting out its timeout.
     *
     * @param requests What the reply holds.
     * @return What each of `requests` answers, in the same order.
     */
    [[nodiscard]] virtual std::vector<PeerRequests<ObjectRequest>::Answer>
    takeObjectRequests(std::span<ObjectRequest const> requests);

    /**
     * The charge for data this node did not ask for: priced like a request for
     * as many entries served from cache, and at least as useless data.
     *
     * @param entries How many entries the data holds.
     * @return The charge.
     */
    static resource::Charge
    computeUnrequestedFee(std::int32_t entries);

    /**
     * Charges for data this node did not ask for, which is dropped. Call on the
     * strand, while the message is being handled.
     *
     * @param entries How many entries the data holds.
     * @param reason Why the charge was made.
     */
    void
    chargeUnrequested(std::int32_t entries, std::string const& reason);

    /**
     * Read-only accessor for the accumulated peer-message charge.
     *
     * Exposed at `protected` scope so test subclasses can verify the
     * oversized-request rejection path (Layer 1) without invoking the
     * full JobQueue handler. Production callers should never read this back —
     * the value is consumed by `charge()`/`disconnect()` internally.
     *
     * @return The current `resource::Charge` accumulated on `fee_`.
     */
    resource::Charge
    currentFeeCharge() const
    {
        return fee_.fee;
    }

    /**
     * Consumes whole protocol frames from the read buffer and starts the next read.
     *
     * Runs on an io_context thread, so nothing escapes it.
     *
     * @param ec Result of the read that delivered @p bytesTransferred.
     * @param bytesTransferred How many bytes arrived into the buffer's output area.
     */
    void
    onReadMessage(ErrorCode ec, std::size_t bytesTransferred);

    /**
     * Moves the readable bytes of the read buffer into a fresh buffer at the kMaxReadBufferBytes
     * ceiling, releasing any blocks a large frame grew. Called from the read loop; no buffer
     * sequence into the read buffer may be held across it.
     */
    void
    rebuildReadBuffer();

    /**
     * Drops and counts what has arrived of a frame handled from its header, then consumes every
     * whole frame at the front of the read buffer. A frame that cannot be read is charged as
     * malformed data and closes the connection.
     *
     * @return The most bytes of one frame consumed from the buffer, 0 if none were, or
     *         `std::nullopt` once the connection is closing, so the caller stops touching it.
     */
    std::optional<std::size_t>
    consumeFrames();

    /**
     * Whether bytes reported for a frame start it, so a message is counted too, or are the rest of
     * one already counted.
     */
    enum class IsNewMessage : bool { No = false, Yes };

    /**
     * Counts bytes of a frame handled from its header under Total and Unknown, as its category
     * comes from the parsed message.
     *
     * @param bytes        How many bytes arrived.
     * @param isNewMessage Whether they start the frame or are the rest of one already counted.
     */
    void
    reportUnknownInbound(std::size_t bytes, IsNewMessage isNewMessage);

    /**
     * Parses the frame at the front of the read buffer.
     *
     * Overridable so a test subclass can drive the read loop without a connected socket.
     *
     * @return How many bytes of the buffer the frame occupied, and why it was refused.
     */
    virtual std::pair<std::size_t, ErrorCode>
    parseFrame();

    /**
     * Starts the next read into @p buffers.
     *
     * Overridable for the same reason as `parseFrame`.
     *
     * @param buffers Where the bytes the read delivers land.
     */
    virtual void
    readInto(boost::beast::multi_buffer::mutable_buffers_type const& buffers);
};

//------------------------------------------------------------------------------

template <class Buffers>
PeerImp::PeerImp(
    Application& app,
    std::unique_ptr<StreamType>&& streamPtr,
    Buffers const& buffers,
    std::shared_ptr<peer_finder::Slot>&& slot,
    HttpResponseType&& response,
    resource::Consumer usage,
    PublicKey const& publicKey,
    ProtocolVersion protocol,
    ID id,
    OverlayImpl& overlay)
    : Child(overlay)
    , app_(app)
    , id_(id)
    , fingerprint_(getFingerprint(slot->remoteEndpoint(), publicKey, to_string(id_)))
    , prefix_(makePrefix(fingerprint_))
    , sink_(app_.getJournal("Peer"), prefix_)
    , pSink_(app_.getJournal("Protocol"), prefix_)
    , journal_(sink_)
    , pJournal_(pSink_)
    , streamPtr_(std::move(streamPtr))
    , socket_(streamPtr_->next_layer().socket())
    , stream_(*streamPtr_)
    , strand_(boost::asio::make_strand(socket_.get_executor()))
    , timer_(WaitableTimer{socket_.get_executor()})
    , remoteAddress_(slot->remoteEndpoint())
    , overlay_(overlay)
    , inbound_(false)
    , protocol_(std::move(protocol))
    , tracking_(Tracking::Unknown)
    , trackingTime_(ClockType::now())
    , publicKey_(publicKey)
    , lastPingTime_(ClockType::now())
    , creationTime_(ClockType::now())
    , squelch_(app_.getJournal("Squelch"))
    , usage_(usage)
    , fee_{.fee = resource::kFeeTrivialPeer}
    , slot_(std::move(slot))
    , response_(std::move(response))
    , headers_(response_)
    , compressionEnabled_(
          peerFeatureEnabled(headers_, kFeatureCompr, "lz4", app_.config().compression)
              ? Compressed::On
              : Compressed::Off)
    , txReduceRelayEnabled_(
          peerFeatureEnabled(headers_, kFeatureTxrr, app_.config().txReduceRelayEnable))
    , ledgerReplayEnabled_(
          peerFeatureEnabled(headers_, kFeatureLedgerReplay, app_.config().ledgerReplay))
    , ledgerReplayMsgHandler_(app, app.getLedgerReplayer())
{
    readBuffer_.commit(
        boost::asio::buffer_copy(readBuffer_.prepare(boost::asio::buffer_size(buffers)), buffers));
    JLOG(journal_.info())
        << "compression enabled " << (compressionEnabled_ == Compressed::On)
        << " vp reduce-relay base squelch enabled "
        << peerFeatureEnabled(headers_, kFeatureVprr, app_.config().vpReduceRelayBaseSquelchEnable)
        << " tx reduce-relay enabled " << txReduceRelayEnabled_ << " on " << remoteAddress_ << " "
        << id_;
}

template <class FwdIt>
void
PeerImp::sendEndpoints(FwdIt first, FwdIt last)
    requires(
        std::is_same_v<typename std::iterator_traits<FwdIt>::value_type, peer_finder::Endpoint>)
{
    protocol::TMEndpoints tm;

    while (first != last)
    {
        auto& tme2(*tm.add_endpoints_v2());
        tme2.set_endpoint(first->address.toString());
        tme2.set_hops(first->hops);
        first++;
    }
    tm.set_version(2);

    send(std::make_shared<Message>(tm, protocol::mtENDPOINTS));
}

}  // namespace xrpl
