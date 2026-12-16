#include <xrpld/overlay/detail/PeerImp.h>

#include <xrpld/app/consensus/RCLCxPeerPos.h>
#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/ledger/InboundLedgers.h>
#include <xrpld/app/ledger/InboundTransactions.h>
#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/LedgerNodeHelpers.h>
#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/ClusterNode.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerRequests.h>
#include <xrpld/overlay/PeerSet.h>
#include <xrpld/overlay/ReduceRelayCommon.h>
#include <xrpld/overlay/Squelch.h>
#include <xrpld/overlay/detail/Budget.h>
#include <xrpld/overlay/detail/Handshake.h>
#include <xrpld/overlay/detail/MessageLimits.h>
#include <xrpld/overlay/detail/OverlayImpl.h>
#include <xrpld/overlay/detail/ProtocolMessage.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>
#include <xrpld/overlay/detail/RepeatFilter.h>
#include <xrpld/overlay/detail/SignerNodeID.h>
#include <xrpld/overlay/detail/TrafficCount.h>
#include <xrpld/overlay/detail/Tuning.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Log.h>
#include <xrpl/basics/SHAMapHash.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/ToString.h>
#include <xrpl/basics/UptimeClock.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/random.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/scope.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/consensus/Validations.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/peerfinder/Slot.h>
#include <xrpl/peerfinder/Types.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/LedgerHeader.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Disposition.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/resource/Gossip.h>
#include <xrpl/resource/Tuning.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/server/Wallet.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapNodeID.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/completion_condition.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/multi_buffer.hpp>
#include <boost/beast/core/ostream.hpp>
#include <boost/system/system_error.hpp>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace xrpl {

namespace detail {

bool
proposalKeyAndSignatureValid(Slice const& nodePubKey, Slice const& sig, Rules const& rules)
{
    if (pq::isValidatorReference(nodePubKey))
        return pq::isEnabled(rules) && sig.size() == pq::signatureBytes(pq::KeyType::UovIp);

    // A DER encoded signature can't be longer than 72 bytes.
    return isKeyAllowed(
               nodePubKey, KeyRole::ValidatorSigning, EnabledAlgorithms::alwaysEnabled()) &&
        std::clamp<std::size_t>(sig.size(), 64, 72) == sig.size();
}

bool
squelchValidatorKeyValid(Slice const& key, Rules const& rules)
{
    return isKeyAllowed(
               key,
               KeyRole::ValidatorMaster | KeyRole::ValidatorSigning,
               EnabledAlgorithms::alwaysEnabled()) ||
        (pq::isEnabled(rules) && pq::isValidatorReference(key));
}

}  // namespace detail

// MessageLimits caps these types without the app headers that hold their limits.
static_assert(
    LedgerMaster::kFetchPackMaxObjects <= MessageLimitsBase::kMaxGetObjectsEntries,
    "the largest fetch pack makeFetchPack builds must fit a TMGetObjectByHash");
static_assert(
    MessageLimitsBase::kMaxValidatorListBlobs == ValidatorList::kMaxSupportedBlobs,
    "a TMValidatorListCollection is capped at the blobs a validator list may hold");

/**
 * The most bytes besides its data that one object of a fetch pack built by makeFetchPack takes:
 * its hash with tag and length (34), ledger sequence with tag (at most 6), its data's tag and
 * length (at most 5, for data up to LedgerMaster::kFetchPackMaxNodeBytes) and its own tag and
 * length within the pack (at most 5).
 */
constexpr std::size_t kFetchPackObjectFramingBytes{34 + 6 + 5 + 5};

/**
 * The most bytes a fetch pack built by makeFetchPack takes besides its objects: the message
 * header, its ledger hash with tag and length (34) and its type and query flags (2 each).
 */
constexpr std::size_t kFetchPackFramingBytes{compression::kHeaderBytes + 34 + 2 + 2};

static_assert(
    (LedgerMaster::kFetchPackMaxObjects * kFetchPackObjectFramingBytes) + kFetchPackFramingBytes <
        tuning::kFreeReplyBytes,
    "an honest fetch pack's framing must fit the bytes a reply is not charged for");

namespace {
/**
 * The threshold above which we treat a peer connection as high latency
 */
constexpr std::chrono::milliseconds kPeerHighLatency{300};

/**
 * How often we PING the peer to check for latency and sendq probe
 */
constexpr std::chrono::seconds kPeerTimerInterval{60};

/**
 * Whether `peer` has no room for ledger data of `type`. A transaction set candidate, which
 * consensus needs promptly, is held back only by bytes.
 */
bool
isSendQueueBusyFor(Peer const& peer, protocol::TMLedgerInfoType type)
{
    return type == protocol::liTS_CANDIDATE ? peer.isSendQueueOverBytes() : peer.isSendQueueBusy();
}

}  // namespace

// TODO: Remove this exclusion once unit tests are added after the hotfix
// release.

PeerImp::PeerImp(
    Application& app,
    ID id,
    std::shared_ptr<peer_finder::Slot> const& slot,
    HttpRequestType&& request,
    PublicKey const& publicKey,
    ProtocolVersion protocol,
    resource::Consumer consumer,
    std::unique_ptr<StreamType>&& streamPtr,
    OverlayImpl& overlay)
    : Child(overlay)
    , app_(app)
    , id_(id)
    , fingerprint_(getFingerprint(slot->remoteEndpoint(), publicKey, to_string(id)))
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
    , inbound_(true)
    , protocol_(std::move(protocol))
    , tracking_(Tracking::Unknown)
    , trackingTime_(ClockType::now())
    , publicKey_(publicKey)
    , lastPingTime_(ClockType::now())
    , creationTime_(ClockType::now())
    , squelch_(app_.getJournal("Squelch"))
    , usage_(consumer)
    , fee_{.fee = resource::kFeeTrivialPeer, .context = ""}
    , slot_(slot)
    , request_(std::move(request))
    , headers_(request_)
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
    JLOG(journal_.info())
        << "compression enabled " << (compressionEnabled_ == Compressed::On)
        << " vp reduce-relay base squelch enabled "
        << peerFeatureEnabled(headers_, kFeatureVprr, app_.config().vpReduceRelayBaseSquelchEnable)
        << " tx reduce-relay enabled " << txReduceRelayEnabled_;
}

std::size_t
PeerImp::maxManifestsMessageSize() const
{
    if (pq::isEnabled(app_.getLedgerMaster().getValidatedRules()))
        return kMaxManifestsMessageBytes;
    return maximumManifestsMessageSize(
        EnabledAlgorithms::alwaysEnabled(),
        trustedManifestCount(app_.config().maxTrustedCount),
        untrustedManifestCount(app_.config().maxUntrustedCount));
}

PeerImp::~PeerImp()
{
    bool const inCluster{cluster()};

    overlay_.deletePeer(id_);
    overlay_.onPeerDeactivate(id_);
    overlay_.peerFinder().onClosed(slot_);
    overlay_.remove(slot_);

    if (inCluster)
    {
        JLOG(journal_.warn()) << name() << " left cluster";
    }
}

// Reads a hash from a protobuf bytes field, or nothing if it is not 32 bytes. An unset field reads
// as empty, so it is rejected too.
static std::optional<UInt256>
parseHash(std::string const& bytes)
{
    if (bytes.size() != UInt256::size())
        return std::nullopt;
    return UInt256::fromRaw(bytes);
}

void
PeerImp::run()
{
    // Unlike other functions in this file, we must use `post` instead of `dispatch` here. Every
    // caller of run() holds OverlayImpl::mutex_, and `dispatch` may execute the handler inline on
    // the calling thread while that mutex is still held. If the handler then calls a function that
    // acquires another lock A, while a different thread holds A and waits for OverlayImpl::mutex_,
    // we deadlock. `post` prevents execution inline on the caller's lock-holding stack; another
    // worker may still start the handler before the caller releases the mutex.
    post(strand_, [self = shared_from_this()] {
        auto const parseLedgerHash = [](std::string_view value) -> std::optional<UInt256> {
            if (UInt256 ret; ret.parseHex(value))
                return ret;

            if (auto const s = base64Decode(value); s.size() == UInt256::size())
                return UInt256::fromRaw(s);

            return std::nullopt;
        };

        std::optional<UInt256> closed;
        std::optional<UInt256> previous;

        if (auto const iter = self->headers_.find("Closed-Ledger"); iter != self->headers_.end())
        {
            closed = parseLedgerHash(iter->value());

            if (!closed)
                self->fail("Malformed handshake data (1)");
        }

        if (auto const iter = self->headers_.find("Previous-Ledger"); iter != self->headers_.end())
        {
            previous = parseLedgerHash(iter->value());

            if (!previous)
                self->fail("Malformed handshake data (2)");
        }

        if (previous && !closed)
            self->fail("Malformed handshake data (3)");

        {
            std::scoped_lock const sl(self->recentLock_);
            if (closed)
                self->closedLedgerHash_ = *closed;
            if (previous)
                self->previousLedgerHash_ = *previous;
        }

        if (self->inbound_)
        {
            self->doAccept();
        }
        else
        {
            self->doProtocolStart();
        }

        // Anything else that needs to be done with the connection should be
        // done in doProtocolStart
    });
}

void
PeerImp::stop()
{
    dispatch(strand_, [self = shared_from_this()] {
        if (!self->socket_.is_open())
            return;

        self->close();
    });
}

//------------------------------------------------------------------------------

void
PeerImp::send(std::shared_ptr<Message> const& m)
{
    if (droppedOversized(*m))
        return;

    // Reserved before the dispatch, so a send still waiting for the strand counts against the
    // limit.
    if (reserveSendQueueBytes(m->getBufferSize()))
    {
        enqueue(m);
        return;
    }

    // Retried on the strand, where the queue may have drained; the peer is failed only if it is
    // refused again and the message would be queued.
    dispatch(strand_, [self = shared_from_this(), m] {
        if (self->reserveSendQueueBytes(m->getBufferSize()))
        {
            self->enqueue(m);
        }
        else if (!self->discarded(*m))
        {
            self->fail("Send queue over byte limit");
        }
    });
}

bool
PeerImp::sendRelayed(std::shared_ptr<Message> const& m)
{
    if (droppedOversized(*m))
        return false;

    if (!reserveRelayedSendQueueBytes(m->getBufferSize()))
    {
        JLOG(journal_.debug()) << "send queue busy, dropping relayed "
                               << TrafficCount::toString(
                                      safeCast<TrafficCount::Category>(m->getCategory()))
                               << " message";
        return false;
    }

    enqueue(m);
    return true;
}

bool
PeerImp::droppedOversized(Message const& m) const
{
    if (!m.oversized())
        return false;

    JLOG(journal_.debug()) << "dropping oversized "
                           << TrafficCount::toString(
                                  safeCast<TrafficCount::Category>(m.getCategory()))
                           << " message";
    return true;
}

void
PeerImp::enqueue(std::shared_ptr<Message> const& m)
{
    dispatch(strand_, [self = shared_from_this(), m] {
        auto const bytes{m->getBufferSize()};

        // A message that is not queued gives back the bytes reserved for it.
        if (self->discarded(*m))
        {
            self->sendQueueBytes_ -= bytes;
            return;
        }

        // The queue's bytes before this message, counting sends still waiting for the strand.
        auto const sendqBytes{self->sendQueueBytes_.load() - bytes};

        // report categorized outgoing traffic
        self->overlay_.reportOutboundTraffic(
            safeCast<TrafficCount::Category>(m->getCategory()),
            m->getBuffer(self->compressionEnabled_).size());

        // report total outgoing traffic
        self->overlay_.reportOutboundTraffic(
            TrafficCount::Category::Total, m->getBuffer(self->compressionEnabled_).size());

        auto const sendqSize = self->sendQueue_.size();

        if (sendqSize < tuning::kTargetSendQueue && sendqBytes < tuning::kDropSendQueueBytes)
        {
            // To detect a peer that does not read from their side of the connection, we expect a
            // peer to have a small sendq periodically: under the target count, and under the byte
            // limit for serving.
            self->largeSendq_ = 0;
        }
        else if (
            auto const sink = self->journal_.debug();
            sink && (sendqSize % tuning::kSendQueueLogFreq) == 0)
        {
            std::string const n = self->name();
            sink << n << " sendq: " << sendqSize << " messages, " << sendqBytes << " bytes";
        }

        self->sendQueue_.push(m);
        self->sendQueueCount_ = self->sendQueue_.size();

        if (sendqSize != 0)
            return;

        boost::asio::async_write(
            self->stream_,
            boost::asio::buffer(self->sendQueue_.front()->getBuffer(self->compressionEnabled_)),
            bind_executor(self->strand_, [self](ErrorCode const& ec, std::size_t bytesTransferred) {
                self->onWriteMessage(ec, bytesTransferred);
            }));
    });
}

bool
PeerImp::discarded(Message& m)
{
    XRPL_ASSERT(
        strand_.running_in_this_thread(), "xrpl::PeerImp::discarded : strand in this thread");

    if (gracefulClose_ || detaching_ || !socket_.is_open())
        return true;

    auto const validator = m.getValidatorKey();
    if (validator && !squelch_.expireSquelch(*validator))
    {
        overlay_.reportOutboundTraffic(
            TrafficCount::Category::SquelchSuppressed, m.getBuffer(compressionEnabled_).size());
        return true;
    }

    return false;
}

bool
PeerImp::isSendQueueBusy() const
{
    return sendQueueCount_ >= tuning::kDropSendQueue || isSendQueueOverBytes();
}

bool
PeerImp::isSendQueueOverBytes() const
{
    return sendQueueBytes_ >= tuning::kDropSendQueueBytes;
}

template <class Refused>
bool
PeerImp::reserveSendQueueBytesUnless(std::size_t const bytes, Refused const& refused)
{
    auto reserved{sendQueueBytes_.load()};
    do
    {
        if (refused(reserved))
            return false;
    } while (!sendQueueBytes_.compare_exchange_weak(reserved, reserved + bytes));
    return true;
}

bool
PeerImp::reserveSendQueueBytes(std::size_t const bytes)
{
    return reserveSendQueueBytesUnless(bytes, [bytes](std::size_t const reserved) {
        return reserved + bytes > tuning::kMaxSendQueueBytes;
    });
}

bool
PeerImp::reserveRelayedSendQueueBytes(std::size_t const bytes)
{
    return reserveSendQueueBytesUnless(
        bytes, [](std::size_t const reserved) { return reserved >= tuning::kDropSendQueueBytes; });
}

void
PeerImp::sendTxQueue()
{
    dispatch(strand_, [self = shared_from_this()] {
        if (!self->txQueue_.empty())
        {
            protocol::TMHaveTransactions ht;
            std::ranges::for_each(
                self->txQueue_, [&](auto const& hash) { ht.add_hashes(hash.data(), hash.size()); });
            JLOG(self->pJournal_.trace()) << "sendTxQueue " << self->txQueue_.size();
            self->txQueue_.clear();
            self->send(std::make_shared<Message>(ht, protocol::mtHAVE_TRANSACTIONS));
        }
    });
}

void
PeerImp::addTxQueue(UInt256 const& hash)
{
    dispatch(strand_, [self = shared_from_this(), hash] {
        if (self->txQueue_.size() == reduce_relay::kMaxTxQueueSize)
        {
            JLOG(self->pJournal_.warn()) << "addTxQueue exceeds the cap";
            self->sendTxQueue();
        }

        self->txQueue_.insert(hash);
        JLOG(self->pJournal_.trace()) << "addTxQueue " << self->txQueue_.size();
    });
}

void
PeerImp::removeTxQueue(UInt256 const& hash)
{
    dispatch(strand_, [self = shared_from_this(), hash] {
        auto const removed = self->txQueue_.erase(hash);
        JLOG(self->pJournal_.trace()) << "removeTxQueue " << removed;
    });
}

void
PeerImp::charge(resource::Charge const& fee, std::string const& context)
{
    dispatch(strand_, [self = shared_from_this(), fee, context] {
        if ((self->usage_.charge(fee, context) == resource::Disposition::Drop) &&
            self->usage_.disconnect(self->pJournal_))
        {
            // Idempotent: only the first worker to observe Drop counts the
            // metric and posts fail().  Without the guard, several queued
            // workers can all see Drop before fail() lands on the strand,
            // overcounting peerDisconnectsCharges_ and posting duplicate
            // shutdowns.  fail(std::string const&) self-posts to strand_
            // when invoked off-strand.
            bool expected = false;
            if (self->chargeDisconnectFired_.compare_exchange_strong(
                    expected, true, std::memory_order_acq_rel))
            {
                self->overlay_.incPeerDisconnectCharges();
                self->fail("charge: Resources");
            }
        }
    });
}

//------------------------------------------------------------------------------

bool
PeerImp::crawl() const
{
    auto const iter = headers_.find("Crawl");
    if (iter == headers_.end())
        return false;
    return boost::iequals(iter->value(), "public");
}

bool
PeerImp::cluster() const
{
    return app_.getCluster().isMember(publicKey_);
}

std::string
PeerImp::getVersion() const
{
    if (inbound_)
        return headers_["User-Agent"];
    return headers_["Server"];
}

json::Value
PeerImp::json()
{
    json::Value ret(json::ValueType::Object);

    ret[jss::public_key] = toBase58(TokenType::NodePublic, publicKey_);
    ret[jss::address] = remoteAddress_.toString();

    if (inbound_)
        ret[jss::inbound] = true;

    if (cluster())
    {
        ret[jss::cluster] = true;

        if (auto const n = name(); !n.empty())
        {
            // Could move here if json::Value supported moving from a string
            ret[jss::name] = n;
        }
    }

    if (auto const d = domain(); !d.empty())
        ret[jss::server_domain] = std::string{d};

    if (auto const nid = headers_["Network-ID"]; !nid.empty())
        ret[jss::network_id] = std::string{nid};

    ret[jss::load] = usage_.balance();

    if (auto const version = getVersion(); !version.empty())
        ret[jss::version] = std::string{version};

    ret[jss::protocol] = to_string(protocol_);

    {
        std::scoped_lock const sl(recentLock_);
        if (latency_)
            ret[jss::latency] = static_cast<json::UInt>(latency_->count());
    }

    ret[jss::uptime] =
        static_cast<json::UInt>(std::chrono::duration_cast<std::chrono::seconds>(uptime()).count());

    std::uint32_t minSeq = 0, maxSeq = 0;
    ledgerRange(minSeq, maxSeq);

    if ((minSeq != 0) || (maxSeq != 0))
        ret[jss::complete_ledgers] = std::to_string(minSeq) + " - " + std::to_string(maxSeq);

    switch (tracking_.load())
    {
        case Tracking::Diverged:
            ret[jss::track] = "diverged";
            break;

        case Tracking::Unknown:
            ret[jss::track] = "unknown";
            break;

        case Tracking::Converged:
            // Nothing to do here
            break;
    }

    UInt256 closedLedgerHash;
    protocol::TMStatusChange lastStatus;
    {
        std::scoped_lock const sl(recentLock_);
        closedLedgerHash = closedLedgerHash_;
        lastStatus = lastStatus_;
    }

    if (closedLedgerHash != beast::kZero)
        ret[jss::ledger] = to_string(closedLedgerHash);

    if (lastStatus.has_newstatus())
    {
        switch (lastStatus.newstatus())
        {
            case protocol::nsCONNECTING:
                ret[jss::status] = "connecting";
                break;

            case protocol::nsCONNECTED:
                ret[jss::status] = "connected";
                break;

            case protocol::nsMONITORING:
                ret[jss::status] = "monitoring";
                break;

            case protocol::nsVALIDATING:
                ret[jss::status] = "validating";
                break;

            case protocol::nsSHUTTING:
                ret[jss::status] = "shutting";
                break;

            default:
                JLOG(pJournal_.warn()) << "Unknown status: " << lastStatus.newstatus();
        }
    }

    ret[jss::metrics] = json::Value(json::ValueType::Object);
    ret[jss::metrics][jss::total_bytes_recv] = std::to_string(metrics_.recv.totalBytes());
    ret[jss::metrics][jss::total_bytes_sent] = std::to_string(metrics_.sent.totalBytes());
    ret[jss::metrics][jss::avg_bps_recv] = std::to_string(metrics_.recv.averageBytes());
    ret[jss::metrics][jss::avg_bps_sent] = std::to_string(metrics_.sent.averageBytes());

    return ret;
}

bool
PeerImp::supportsFeature(ProtocolFeature f) const
{
    switch (f)
    {
        case ProtocolFeature::LedgerNodeDepth:
            return protocol_ >= makeProtocol(2, 3);
        case ProtocolFeature::LedgerReplay:
            return ledgerReplayEnabled_;
    }
    return false;
}

//------------------------------------------------------------------------------

bool
PeerImp::hasLedger(UInt256 const& hash, std::uint32_t seq) const
{
    {
        std::scoped_lock const sl(recentLock_);
        if ((seq != 0) && (seq >= minLedger_) && (seq <= maxLedger_) &&
            (tracking_.load() == Tracking::Converged))
            return true;
        if (std::ranges::find(recentLedgers_, hash) != recentLedgers_.end())
            return true;
    }
    return false;
}

void
PeerImp::ledgerRange(std::uint32_t& minSeq, std::uint32_t& maxSeq) const
{
    std::scoped_lock const sl(recentLock_);

    minSeq = minLedger_;
    maxSeq = maxLedger_;
}

bool
PeerImp::hasTxSet(UInt256 const& hash) const
{
    std::scoped_lock const sl(recentLock_);
    return std::ranges::find(recentTxSets_, hash) != recentTxSets_.end();
}

void
PeerImp::cycleStatus()
{
    // Operations on closedLedgerHash_ and previousLedgerHash_ must be
    // guarded by recentLock_.
    std::scoped_lock const sl(recentLock_);
    previousLedgerHash_ = closedLedgerHash_;
    closedLedgerHash_.zero();
}

bool
PeerImp::hasRange(std::uint32_t uMin, std::uint32_t uMax)
{
    std::scoped_lock const sl(recentLock_);
    return (tracking_ != Tracking::Diverged) && (uMin >= minLedger_) && (uMax <= maxLedger_);
}

void
PeerImp::addLedgerDataRequest(UInt256 const& ledgerHash)
{
    ledgerDataRequests_.addUpTo(
        ledgerHash, tuning::kMaxAwaitedRepliesPerHash, tuning::kLedgerDataRequestTimeout);
}

PeerRequests<UInt256>::Answer
PeerImp::takeLedgerDataRequest(UInt256 const& ledgerHash)
{
    return ledgerDataRequests_.take(ledgerHash);
}

void
PeerImp::addTxSetRequest(UInt256 const& setHash)
{
    // A set is acquired in seconds, so its requests keep the default timeout.
    txSetRequests_.addUpTo(setHash, tuning::kMaxAwaitedRepliesPerHash);
}

PeerRequests<UInt256>::Answer
PeerImp::takeTxSetRequest(UInt256 const& setHash)
{
    return txSetRequests_.take(setHash);
}

bool
PeerImp::addRelayedRequest(RelayedRequest const& request, resource::Charge const& fee)
{
    auto balance{relayedBalance_.lock()};
    auto const now{stopwatch().now()};
    if (!hasRelayedBalanceRoom(balance->value(now), std::get<Peer::ID>(request)))
        return false;

    relayedRequests_.add(request);
    balance->add(fee.cost(), now);
    return true;
}

bool
PeerImp::admitRelayedRequest(resource::Charge const& fee)
{
    auto balance{servedRelayedBalance_.lock()};
    auto const now{stopwatch().now()};
    if (balance->value(now) >= tuning::kMaxRelayedBalance)
        return false;

    balance->add(fee.cost(), now);
    return true;
}

bool
PeerImp::hasRelayedAllowance() const
{
    return servedRelayedBalance_.lock()->value(stopwatch().now()) < tuning::kMaxRelayedBalance;
}

bool
PeerImp::hasRelayedRequestRoom(Peer::ID const requester) const
{
    // Held through the check, so no request is recorded meanwhile. Not const: reading the balance
    // applies its decay.
    auto balance{relayedBalance_.lock()};
    return hasRelayedBalanceRoom(balance->value(stopwatch().now()), requester);
}

bool
PeerImp::hasRelayedBalanceRoom(std::int64_t const balance, Peer::ID const requester) const
{
    // A reply's charge is added to the balance when it arrives, so until then each counts as a
    // full-size reply's charge, measured over the decay window.
    static auto const kLargestReplyCost{computeReplyBytesFee(tuning::kSoftMaxReplyBytes).cost()};
    auto const reserve{kLargestReplyCost / resource::kDecayWindowSeconds};
    auto const pending{static_cast<std::int64_t>(relayedRequests_.pendingReplies())};
    if (balance + (pending * reserve) >= tuning::kMaxRelayedBalance)
        return false;

    // A share for each requester, so one cannot hold all of this peer's room.
    auto const fromRequester = [requester](RelayedRequest const& request) {
        return std::get<Peer::ID>(request) == requester;
    };
    return relayedRequests_.pendingReplies(fromRequester) < tuning::kMaxRelayedRepliesPerRequester;
}

void
PeerImp::addObjectRequests(std::span<ObjectRequest const> requests)
{
    objectRequests_.add(
        requests, [](ObjectRequest const& request) { return objectRequestTimeout(request.first); });
}

//------------------------------------------------------------------------------

void
PeerImp::close()
{
    XRPL_ASSERT(strand_.running_in_this_thread(), "xrpl::PeerImp::close : strand in this thread");
    if (!socket_.is_open())
        return;

    detaching_ = true;  // DEPRECATED

    cancelTimer();
    ErrorCode ec;
    socket_.close(ec);  // NOLINT(bugprone-unused-return-value)

    overlay_.incPeerDisconnect();
    JLOG((inbound_ ? journal_.debug() : journal_.info())) << "close: Closed";
}

void
PeerImp::fail(std::string const& reason)
{
    dispatch(strand_, [self = shared_from_this(), reason] {
        if (self->journal_.active(beast::Severity::Warning) && self->socket_.is_open())
        {
            std::string const n = self->name();
            JLOG(self->journal_.warn()) << n << " failed: " << reason;
        }
        self->close();
    });
}

void
PeerImp::fail(std::string const& name, ErrorCode ec)
{
    XRPL_ASSERT(strand_.running_in_this_thread(), "xrpl::PeerImp::fail : strand in this thread");
    if (!socket_.is_open())
        return;

    JLOG(journal_.warn()) << name << ": " << ec.message();

    close();
}

void
PeerImp::failNoThrow(std::string_view name, std::string_view what) noexcept
{
    try
    {
        fail(std::format("{}: {}", name, what));

        // The first hit of an instrumentation site allocates in an Antithesis build, so it stays
        // inside the guard and runs after the connection is closed.
        SOMETIMES(true, "xrpl::PeerImp::failNoThrow : a peer handler threw");
    }
    // LCOV_EXCL_START
    catch (...)
    {
        // Closing is the only part that has to happen, and this overload needs no memory. Cancel
        // the timer first, as close() does: its pending wait holds a reference and would keep this
        // peer alive until the wait expires.
        cancelTimer();

        ErrorCode ec;
        socket_.close(ec);  // NOLINT(bugprone-unused-return-value)
    }
    // LCOV_EXCL_STOP
}

void
PeerImp::gracefulClose()
{
    XRPL_ASSERT(
        strand_.running_in_this_thread(), "xrpl::PeerImp::gracefulClose : strand in this thread");
    XRPL_ASSERT(socket_.is_open(), "xrpl::PeerImp::gracefulClose : socket is open");
    XRPL_ASSERT(!gracefulClose_, "xrpl::PeerImp::gracefulClose : socket is not closing");
    gracefulClose_ = true;
    if (!sendQueue_.empty())
        return;
    setTimer();
    stream_.async_shutdown(bind_executor(
        strand_, [self = shared_from_this()](ErrorCode const& ec) { self->onShutdown(ec); }));
}

void
PeerImp::setTimer()
{
    if (!socket_.is_open())
        return;

    try
    {
        timer_.expires_after(kPeerTimerInterval);
    }
    catch (boost::system::system_error const& e)
    {
        JLOG(journal_.error()) << "setTimer: " << e.code();
        return;
    }
    timer_.async_wait(bind_executor(
        strand_, [self = shared_from_this()](ErrorCode const& ec) { self->onTimer(ec); }));
}

// convenience for ignoring the error code
void
PeerImp::cancelTimer() noexcept
{
    try
    {
        timer_.cancel();
    }
    catch (boost::system::system_error const&)  // NOLINT(bugprone-empty-catch)
    {
        // ignored
    }
}

//------------------------------------------------------------------------------

std::string
PeerImp::makePrefix(std::string const& fingerprint)
{
    std::stringstream ss;
    ss << "[" << fingerprint << "] ";
    return ss.str();
}

void
PeerImp::onTimer(ErrorCode const& ec)
{
    if (!socket_.is_open())
        return;

    if (ec)
    {
        if (ec == boost::asio::error::operation_aborted)
            return;

        // This should never happen
        JLOG(journal_.error()) << "onTimer: " << ec.message();
        close();
        return;
    }

    if (largeSendq_++ >= tuning::kSendqIntervals)
    {
        fail("Large send queue");
        return;
    }

    if (auto const t = tracking_.load(); !inbound_ && t != Tracking::Converged)
    {
        ClockType::duration duration;

        {
            std::scoped_lock const sl(recentLock_);
            duration = ClockType::now() - trackingTime_;
        }

        if ((t == Tracking::Diverged && (duration > app_.config().maxDivergedTime)) ||
            (t == Tracking::Unknown && (duration > app_.config().maxUnknownTime)))
        {
            overlay_.peerFinder().onFailure(slot_);
            fail("Not useful");
            return;
        }
    }

    // Already waiting for PONG
    if (lastPingSeq_)
    {
        fail("Ping Timeout");
        return;
    }

    lastPingTime_ = ClockType::now();
    lastPingSeq_ = randInt<std::uint32_t>();

    protocol::TMPing message;
    message.set_type(protocol::TMPing::ptPING);
    message.set_seq(*lastPingSeq_);

    send(std::make_shared<Message>(message, protocol::mtPING));
    setTimer();
}

void
PeerImp::onShutdown(ErrorCode ec)
{
    cancelTimer();

    if (ec)
    {
        // - eof: the stream was cleanly closed
        // - operation_aborted: an expired timer (slow shutdown)
        // - stream_truncated: the tcp connection closed (no handshake) it could
        // occur if a peer does not perform a graceful disconnect
        // - broken_pipe: the peer is gone
        bool const shouldLog =
            (ec != boost::asio::error::eof && ec != boost::asio::error::operation_aborted &&
             !ec.message().contains("application data after close notify"));

        if (shouldLog)
        {
            JLOG(journal_.debug()) << "onShutdown: " << ec.message();
        }
    }

    close();
}

//------------------------------------------------------------------------------
void
PeerImp::doAccept()
{
    XRPL_ASSERT(readBuffer_.size() == 0, "xrpl::PeerImp::doAccept : empty read buffer");

    auto const sharedValue = makeSharedValue(*streamPtr_, journal_);

    // This shouldn't fail since we already computed
    // the shared value successfully in OverlayImpl
    if (!sharedValue)
    {
        fail("makeSharedValue: Unexpected failure");
        return;
    }

    JLOG(journal_.info()) << "Protocol: " << to_string(protocol_);

    if (auto member = app_.getCluster().member(publicKey_))
    {
        {
            std::unique_lock const lock{nameMutex_};
            name_ = *member;
        }
        JLOG(journal_.info()) << "Cluster name: " << *member;
    }

    // XXX Set timer: connection is in grace period to be useful.
    // XXX Set timer: connection idle (idle may vary depending on connection
    // type.)

    auto const writeBuffer = std::make_shared<boost::beast::multi_buffer>();

    boost::beast::ostream(*writeBuffer) << makeResponse(
        !overlay_.peerFinder().config().peerPrivate,
        request_,
        overlay_.setup().publicIp,
        remoteAddress_.address(),
        *sharedValue,
        overlay_.setup().networkID,
        protocol_,
        app_);

    // Write the whole buffer and only start protocol when that's done.
    boost::asio::async_write(
        stream_,
        writeBuffer->data(),
        boost::asio::transfer_all(),
        bind_executor(
            strand_,
            [this, writeBuffer, self = shared_from_this()](
                ErrorCode ec, std::size_t bytesTransferred) {
                if (!socket_.is_open())
                    return;
                if (ec)
                {
                    if (ec == boost::asio::error::operation_aborted)
                        return;

                    fail("onWriteResponse", ec);
                    return;
                }

                if (writeBuffer->size() == bytesTransferred)
                {
                    // Activate only now: an activated peer is sent broadcasts and endpoints, so a
                    // send during the write would start a second write on the stream.
                    overlay_.activate(self);
                    doProtocolStart();
                    return;
                }
                fail("Failed to write header");
                return;
            }));
}

std::string
PeerImp::name() const
{
    std::shared_lock const readLock{nameMutex_};
    return name_;
}

std::string
PeerImp::domain() const
{
    return headers_["Server-Domain"];
}

//------------------------------------------------------------------------------

// Protocol logic

void
PeerImp::doProtocolStart()
{
    onReadMessage(ErrorCode(), 0);

    // That call is synchronous and can close this peer: on an outbound
    // connection the constructor seeds the read buffer with whatever the
    // handshake left, so the first parse happens here rather than from a socket
    // read. Nothing below may run on a closed peer.
    if (!socket_.is_open())
        return;

    // Send all the validator lists that have been loaded
    if (inbound_)
    {
        app_.getValidators().forEachAvailable(
            [&](std::string const& manifest,
                std::uint32_t version,
                std::map<std::size_t, ValidatorBlobInfo> const& blobInfos,
                PublicKey const& pubKey,
                std::size_t maxSequence,
                UInt256 const& hash) {
                ValidatorList::sendValidatorList(
                    *this,
                    0,
                    pubKey,
                    maxSequence,
                    version,
                    manifest,
                    blobInfos,
                    app_.getHashRouter(),
                    pJournal_);

                // Don't send it next time.
                app_.getHashRouter().addSuppressionPeer(hash, id_);
            });
    }

    for (auto const& m : overlay_.getManifestsMessages())
        send(m);

    setTimer();
}

void
PeerImp::onReadMessage(ErrorCode ec, std::size_t bytesTransferred)
{
    // This runs on an io_context thread, so nothing may escape the handler.
    try
    {
        if (!socket_.is_open())
            return;

        if (ec)
        {
            if (ec == boost::asio::error::operation_aborted)
                return;

            if (ec == boost::asio::error::eof)
            {
                JLOG(journal_.info()) << "EOF";
                gracefulClose();
                return;
            }

            fail("onReadMessage", ec);
            return;
        }

        if (auto const stream = journal_.trace())
        {
            stream << "onReadMessage: "
                   << (bytesTransferred > 0 ? to_string(bytesTransferred) + " bytes" : "");
        }

        metrics_.recv.addMessage(bytesTransferred);

        readBuffer_.commit(bytesTransferred);

        auto const largestConsumed = consumeFrames();
        if (!largestConsumed)
            return;

        // Every complete frame is consumed, so what is left is one incomplete frame and the
        // reservation below fits under the ceiling.
        if (readBuffer_.size() > tuning::kMaxFrameBytes)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::PeerImp::onReadMessage : read buffer past the frame limit");
            fail("onReadMessage: read buffer past the frame limit");
            return;
            // LCOV_EXCL_STOP
        }

        // Release the blocks a large frame grew, so their capacity does not outlive it. Two tests
        // decide this, because capacity() does not count the consumed prefix of the block the last
        // consume() left the front at: a frame ending near the end of its block leaves that block
        // allocated while the capacity reads as small.
        //
        // The capacity test covers a frame that is still arriving; the slack factor keeps a frame
        // spanning many reads from being released mid-delivery. The consumed-frame test covers a
        // drained frame whose blocks the capacity does not show. The high-water mark keeps ordinary
        // traffic, which reuses one block, from freeing and reallocating it on every read.
        // Either way the buffer is rebuilt fresh at the kMaxReadBufferBytes ceiling, holding only
        // what is still readable, so the consumed prefix is reclaimed and the copy it costs is
        // bounded by that readable size.
        //
        // Nothing may hold a buffer sequence into readBuffer_ across this call: the parse above has
        // finished with it, and the read below takes its buffers afterwards.
        bool const excessCapacity = readBuffer_.capacity() >
            std::max(tuning::kReadBufferHighWater,
                     tuning::kReadBufferSlackFactor * readBuffer_.size());
        bool const drainedLargeFrame = *largestConsumed > tuning::kReadBufferHighWater;
        if (excessCapacity || drainedLargeFrame)
        {
            rebuildReadBuffer();
        }

        readInto(readBuffer_.prepare(tuning::kReadBufferBytes));
    }
    // Reporting and instrumentation allocate, so both go through failNoThrow.
    catch (std::exception const& e)
    {
        failNoThrow("onReadMessage", e.what());
    }
    catch (...)
    {
        failNoThrow("onReadMessage", "unknown exception");
    }
}

void
PeerImp::rebuildReadBuffer()
{
    // Move the readable bytes into a fresh buffer at the ceiling so the blocks a large frame grew
    // are freed. The fresh buffer carries kMaxReadBufferBytes through the move-assignment, and an
    // empty buffer copies nothing.
    boost::beast::multi_buffer rebuilt{tuning::kMaxReadBufferBytes};
    rebuilt.commit(
        boost::asio::buffer_copy(rebuilt.prepare(readBuffer_.size()), readBuffer_.data()));
    readBuffer_ = std::move(rebuilt);
}

std::optional<std::size_t>
PeerImp::consumeFrames()
{
    // The rest of a frame handled from its header is dropped as it arrives, and counted where
    // onMessageUnknown and onMessageRejected counted its start.
    auto const skipped{std::min(skipBytes_, readBuffer_.size())};
    readBuffer_.consume(skipped);
    skipBytes_ -= skipped;
    if (skipped > 0)
        reportUnknownInbound(skipped, IsNewMessage::No);

    std::size_t largestConsumed = 0;
    while (readBuffer_.size() > 0)
    {
        auto const [bytesConsumed, ec] = parseFrame();

        if (ec)
        {
            // A frame that cannot be read leaves no way to find the next one.
            charge(resource::kFeeMalformedData, "malformed frame");
            fail("onReadMessage", ec);
            return std::nullopt;
        }

        if (!socket_.is_open())
            return std::nullopt;

        if (gracefulClose_)
            return std::nullopt;

        if (bytesConsumed == 0)
            break;

        // A frame handled from its header is consumed whole, the bytes yet to arrive included.
        auto const buffered{std::min(bytesConsumed, readBuffer_.size())};
        skipBytes_ = bytesConsumed - buffered;
        readBuffer_.consume(buffered);
        largestConsumed = std::max(largestConsumed, buffered);
    }

    return largestConsumed;
}

std::pair<std::size_t, PeerImp::ErrorCode>
PeerImp::parseFrame()
{
    using namespace std::chrono_literals;
    return perf::measureDurationAndLog(
        [this] { return invokeProtocolMessage(readBuffer_.data(), *this); },
        "invokeProtocolMessage",
        350ms,
        journal_);
}

void
PeerImp::readInto(boost::beast::multi_buffer::mutable_buffers_type const& buffers)
{
    // Timeout on writes only
    stream_.async_read_some(
        buffers,
        bind_executor(
            strand_,
            [self = shared_from_this()](ErrorCode const& ec, std::size_t bytesTransferred) {
                self->onReadMessage(ec, bytesTransferred);
            }));
}

void
PeerImp::onWriteMessage(ErrorCode ec, std::size_t bytesTransferred)
{
    if (!socket_.is_open())
        return;

    if (ec)
    {
        if (ec == boost::asio::error::operation_aborted)
            return;

        fail("onWriteMessage", ec);
        return;
    }
    if (auto const stream = journal_.trace())
    {
        stream << "onWriteMessage: "
               << (bytesTransferred > 0 ? to_string(bytesTransferred) + " bytes" : "");
    }

    metrics_.sent.addMessage(bytesTransferred);

    XRPL_ASSERT(!sendQueue_.empty(), "xrpl::PeerImp::onWriteMessage : non-empty send buffer");
    sendQueueBytes_ -= sendQueue_.front()->getBufferSize();
    sendQueue_.pop();
    sendQueueCount_ = sendQueue_.size();
    if (!sendQueue_.empty())
    {
        // Timeout on writes only
        boost::asio::async_write(
            stream_,
            boost::asio::buffer(sendQueue_.front()->getBuffer(compressionEnabled_)),
            bind_executor(
                strand_,
                [self = shared_from_this()](ErrorCode const& ec, std::size_t bytesTransferred) {
                    self->onWriteMessage(ec, bytesTransferred);
                }));
        return;
    }

    if (gracefulClose_)
    {
        stream_.async_shutdown(bind_executor(
            strand_, [self = shared_from_this()](ErrorCode const& ec) { self->onShutdown(ec); }));
        return;
    }
}

//------------------------------------------------------------------------------
//
// ProtocolHandler
//
//------------------------------------------------------------------------------

void
PeerImp::onMessageUnknown(std::uint16_t type, std::size_t size)
{
    JLOG(journal_.trace()) << "onMessageUnknown: type " << type;

    reportUnknownInbound(size, IsNewMessage::Yes);

    charge(resource::kFeeUselessData, "unknown type");
}

void
PeerImp::reportUnknownInbound(std::size_t bytes, IsNewMessage isNewMessage)
{
    for (auto const category : {TrafficCount::Category::Total, TrafficCount::Category::Unknown})
    {
        if (isNewMessage == IsNewMessage::Yes)
        {
            overlay_.reportInboundTraffic(category, bytes);
        }
        else
        {
            overlay_.reportInboundBytes(category, bytes);
        }
    }
}

void
PeerImp::onMessageRejected(std::uint16_t type, RejectedSize const& size, MessageRejection reason)
{
    auto const why = [reason] {
        switch (reason)
        {
            case MessageRejection::Oversized:
                return "oversized message";
            case MessageRejection::OverConfiguredSize:
                return "over configured size";
            case MessageRejection::TooManyEntries:
                return "too many entries";
            case MessageRejection::EntryTooSmall:
                return "entry too small";
            case MessageRejection::TooManyUnknownFields:
                return "too many unknown fields";
            case MessageRejection::RepeatedSingularField:
                return "repeated singular field";
            case MessageRejection::NotFromCluster:
                return "unknown cluster";
        }
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::PeerImp::onMessageRejected : unknown rejection");
        return "rejected message";
        // LCOV_EXCL_STOP
    }();
    JLOG(pJournal_.debug()) << "onMessageRejected: " << protocolMessageName(type) << ", "
                            << size.received << " of " << size.wire << " wire bytes received, "
                            << size.uncompressed << " uncompressed, " << why;

    reportUnknownInbound(size.received, IsNewMessage::Yes);

    // Older releases relay these as received (with unknown fields before 3.4.0, and before 3.5.0
    // oversized, or a TMGetLedger with too many node IDs), so the sender may be an honest relay.
    // Ledger data over its node cap is not relayed by them, but costs no more than unknown fields.
    if (type == protocol::mtVALIDATION || type == protocol::mtPROPOSE_LEDGER ||
        type == protocol::mtGET_LEDGER || type == protocol::mtLEDGER_DATA)
    {
        charge(resource::kFeeTrivialPeer, why);
        return;
    }

    // No conforming peer sends too many or too small entries, or too many unknown or repeated
    // singular fields, so these are invalid data. A TMGetObjectByHash over its cap may be
    // a query or a reply, so it pays the query's oversized charge, which is the larger. Size limits
    // are estimates, so an oversized message is useless data, as is a cluster message from outside
    // the cluster. A relay configured with larger manifest counts may send a TMManifests over this
    // node's configured size, so that costs what any message does.
    switch (reason)
    {
        case MessageRejection::TooManyEntries:
            charge(
                type == protocol::mtGET_OBJECTS
                    ? computeOversizedGetObjectByHashFee(
                          true, static_cast<std::size_t>(tuning::kHardMaxReplyNodes))
                    : resource::kFeeInvalidData,
                why);
            break;
        case MessageRejection::EntryTooSmall:
        case MessageRejection::TooManyUnknownFields:
        case MessageRejection::RepeatedSingularField:
            charge(resource::kFeeInvalidData, why);
            break;
        case MessageRejection::Oversized:
        case MessageRejection::NotFromCluster:
            charge(resource::kFeeUselessData, why);
            break;
        case MessageRejection::OverConfiguredSize:
            charge(resource::kFeeTrivialPeer, why);
            break;
    }
}

void
PeerImp::onMessageBegin(
    std::uint16_t type,
    std::shared_ptr<::google::protobuf::Message> const& m,
    std::size_t size,
    std::size_t uncompressedSize,
    bool isCompressed)
{
    auto const name = protocolMessageName(type);
    loadEvent_ = app_.getJobQueue().makeLoadEvent(JtPeer, name);
    fee_ = {.fee = resource::kFeeTrivialPeer, .context = name};
    inboundMessageBytes_ = uncompressedSize + compression::kHeaderBytes;

    auto const category = TrafficCount::attribute(
        TrafficCount::categorize(*m, static_cast<protocol::MessageType>(type), true),
        cluster() ? TrafficCount::IsFromCluster::Yes : TrafficCount::IsFromCluster::No);

    // report total incoming traffic
    overlay_.reportInboundTraffic(TrafficCount::Category::Total, size);

    // increase the traffic received for a specific category
    overlay_.reportInboundTraffic(category, size);

    using namespace protocol;
    if ((type == MessageType::mtTRANSACTION || type == MessageType::mtHAVE_TRANSACTIONS ||
         type == MessageType::mtTRANSACTIONS ||
         // GET_OBJECTS
         category == TrafficCount::Category::GetTransactions ||
         // GET_LEDGER
         category == TrafficCount::Category::LdTscGet ||
         category == TrafficCount::Category::LdTscShare ||
         // LEDGER_DATA
         category == TrafficCount::Category::GlTscShare ||
         category == TrafficCount::Category::GlTscGet) &&
        (txReduceRelayEnabled() || app_.config().txReduceRelayMetrics))
    {
        overlay_.addTxMetrics(static_cast<MessageType>(type), static_cast<std::uint64_t>(size));
    }
    JLOG(journal_.trace()) << "onMessageBegin: " << type << " " << size << " " << uncompressedSize
                           << " " << isCompressed;
}

void
PeerImp::onMessageEnd(std::uint16_t, std::shared_ptr<::google::protobuf::Message> const&)
{
    loadEvent_.reset();
    charge(fee_.fee, fee_.context);
    inboundMessageBytes_ = 0;
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMManifests> const& m)
{
    auto const s = m->list_size();

    if (s == 0)
    {
        fee_.update(resource::kFeeUselessData, "empty");
        return;
    }

    if (s > 100)
        fee_.update(resource::kFeeModerateBurdenPeer, "oversize");

    // Enqueue onto the overlay's bounded intake queue instead of adding a job
    // per message. A single JtManifest job drains the queue serially, so a
    // flood cannot fan out across the worker pool or grow memory without
    // bound. OverlayImpl::onManifests still bounds the untrusted work and
    // charges the fee if the untrusted count exceeds the per-message cap;
    // trusted manifests are always processed and not counted against it.
    //
    // The in-memory size feeds the queue's byte budget. SpaceUsedLong() walks
    // the message once (O(number of manifest entries)) and estimates retained
    // heap, not the smaller serialized size, so a flood of tiny entries cannot
    // stay under the budget while pinning far more memory. Computed here on the
    // peer's IO strand, off the queue lock, so the drain path never pays for it
    // and the queue mutex is never held across the traversal.
    overlay_.enqueueManifests(m, shared_from_this(), m->SpaceUsedLong());
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMPing> const& m)
{
    if (m->type() == protocol::TMPing::ptPING)
    {
        // We have received a ping request, reply with a pong.
        fee_.update(resource::kFeeModerateBurdenPeer, "ping request");
        protocol::TMPing pong;
        pong.set_type(protocol::TMPing::ptPONG);
        if (m->has_seq())
            pong.set_seq(m->seq());
        send(std::make_shared<Message>(pong, protocol::mtPING));
        return;
    }

    if (m->type() == protocol::TMPing::ptPONG && m->has_seq())
    {
        // Only reset the ping sequence if we actually received a
        // PONG with the correct cookie. That way, any peers which
        // respond with incorrect cookies will eventually time out.
        if (m->seq() == lastPingSeq_)
        {
            lastPingSeq_.reset();

            // Update latency estimate
            auto const rtt =
                std::chrono::round<std::chrono::milliseconds>(ClockType::now() - lastPingTime_);

            std::scoped_lock const sl(recentLock_);

            if (latency_)
            {
                latency_ = (*latency_ * 7 + rtt) / 8;
            }
            else
            {
                latency_ = rtt;
            }
        }

        return;
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMCluster> const& m)
{
    // VFALCO NOTE I think we should drop the peer immediately
    // A message from outside the cluster is dropped before parsing (see MessageLimits); this is
    // a backstop.
    if (!cluster())
    {
        fee_.update(resource::kFeeUselessData, "unknown cluster");
        return;
    }

    for (int i = 0; i < m->clusternodes().size(); ++i)
    {
        protocol::TMClusterNode const& node = m->clusternodes(i);

        std::string name;
        if (node.has_nodename())
            name = node.nodename();

        auto const publicKey = parseBase58<PublicKey>(TokenType::NodePublic, node.publickey());

        // NIKB NOTE We should drop the peer immediately if
        // they send us a public key we can't parse
        if (publicKey)
        {
            auto const reportTime = NetClock::time_point{NetClock::duration{node.reporttime()}};

            app_.getCluster().update(*publicKey, name, node.nodeload(), reportTime);
        }
    }

    int const loadSources = m->loadsources().size();
    if (loadSources != 0)
    {
        resource::Gossip gossip;
        gossip.items.reserve(loadSources);
        for (int i = 0; i < m->loadsources().size(); ++i)
        {
            protocol::TMLoadSource const& node = m->loadsources(i);
            resource::Gossip::Item item;
            item.address = beast::ip::Endpoint::fromString(node.name());
            item.balance = static_cast<int>(
                std::min<std::uint32_t>(node.cost(), std::numeric_limits<int>::max()));
            if (item.address != beast::ip::Endpoint())
                gossip.items.push_back(item);
        }
        overlay_.resourceManager().importConsumers(name(), gossip);
    }

    // Calculate the cluster fee:
    auto const thresh = app_.getTimeKeeper().now() - 90s;
    std::uint32_t clusterFee = 0;

    std::vector<std::uint32_t> fees;
    fees.reserve(app_.getCluster().size());

    app_.getCluster().forEach([&fees, thresh](ClusterNode const& status) {
        if (status.getReportTime() >= thresh)
            fees.push_back(status.getLoadFee());
    });

    if (!fees.empty())
    {
        auto const index = fees.size() / 2;
        std::nth_element(fees.begin(), fees.begin() + index, fees.end());
        clusterFee = fees[index];
    }

    app_.getFeeTrack().setClusterFee(clusterFee);
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMEndpoints> const& m)
{
    // Don't allow endpoints from peers that are not known tracking or are
    // not using a version of the message that we support:
    if (tracking_.load() != Tracking::Converged || m->version() != 2)
        return;

    // Also dropped before parsing (see MessageLimits); this is a backstop.
    if (m->endpoints_v2().size() > MessageLimitsBase::kMaxEndpoints)
    {
        fee_.update(resource::kFeeUselessData, "endpoints too large");
        return;
    }

    std::vector<peer_finder::Endpoint> endpoints;
    endpoints.reserve(m->endpoints_v2().size());

    auto malformed = 0;
    for (auto const& tm : m->endpoints_v2())
    {
        auto result = beast::ip::Endpoint::fromStringChecked(tm.endpoint());

        if (!result)
        {
            JLOG(pJournal_.error())
                << "failed to parse incoming endpoint: {" << tm.endpoint() << "}";
            malformed++;
            continue;
        }

        // If hops == 0, this Endpoint describes the peer we are connected
        // to -- in that case, we take the remote address seen on the
        // socket and store that in the ip::Endpoint. If this is the first
        // time, then we'll verify that their listener can receive incoming
        // by performing a connectivity test.  if hops > 0, then we just
        // take the address/port we were given
        if (tm.hops() == 0)
            result = remoteAddress_.atPort(result->port());

        endpoints.emplace_back(*result, tm.hops());
    }

    // Charge the peer for each malformed endpoint. As there still may be
    // multiple valid endpoints we don't return early.
    if (malformed > 0)
    {
        fee_.update(
            resource::kFeeInvalidData * malformed,
            std::to_string(malformed) + " malformed endpoints");
    }

    if (!endpoints.empty())
        overlay_.peerFinder().onEndpoints(slot_, endpoints);
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMTransaction> const& m)
{
    handleTransaction(m, true, false);
}

void
PeerImp::handleTransaction(
    std::shared_ptr<protocol::TMTransaction> const& m,
    bool eraseTxQueue,
    bool batch)
{
    XRPL_ASSERT(eraseTxQueue != batch, ("xrpl::PeerImp::handleTransaction : valid inputs"));
    if (tracking_.load() == Tracking::Diverged)
        return;

    if (app_.getOPs().isNeedNetworkLedger())
    {
        // If we've never been in synch, there's nothing we can do
        // with a transaction
        JLOG(pJournal_.debug()) << "Ignoring incoming transaction: Need network ledger";
        return;
    }

    SerialIter sit(makeSlice(m->rawtransaction()));

    try
    {
        auto const stx = std::make_shared<STTx const>(sit);
        UInt256 const txID = stx->getTransactionID();

        // Charge strongly for attempting to relay a txn with tfInnerBatchTxn
        // LCOV_EXCL_START
        /*
           There is no need to check whether the featureBatchV1_1 amendment is
           enabled.

           * If the `tfInnerBatchTxn` flag is set, and the amendment is
           enabled, then it's an invalid transaction because inner batch
           transactions should not be relayed.
           * If the `tfInnerBatchTxn` flag is set, and the amendment is *not*
           enabled, then the transaction is malformed because it's using an
           "unknown" flag. There's no need to waste the resources to send it
           to the transaction engine.

           We don't normally check transaction validity at this level, but
           since we _need_ to check it when the amendment is enabled, we may as
           well drop it if the flag is set regardless.
        */
        if (stx->isFlag(tfInnerBatchTxn))
        {
            JLOG(pJournal_.warn()) << "Ignoring Network relayed Tx containing "
                                      "tfInnerBatchTxn (handleTransaction).";
            fee_.update(resource::kFeeModerateBurdenPeer, "inner batch txn");
            return;
        }
        // LCOV_EXCL_STOP

        HashRouterFlags flags = HashRouterFlags::UNDEFINED;
        static constexpr std::chrono::seconds kTxInterval = 10s;

        if (!app_.getHashRouter().shouldProcess(txID, id_, flags, kTxInterval))
        {
            // we have seen this transaction recently
            if (any(flags & HashRouterFlags::BAD))
            {
                fee_.update(resource::kFeeUselessData, "known bad");
                JLOG(pJournal_.debug()) << "Ignoring known bad tx " << txID;
            }

            // Erase only if the server has seen this tx. If the server has not
            // seen this tx then the tx could not has been queued for this peer.
            else if (eraseTxQueue && txReduceRelayEnabled())
            {
                removeTxQueue(txID);
            }

            overlay_.reportInboundTraffic(
                TrafficCount::Category::TransactionDuplicate, Message::messageSize(*m));

            return;
        }

        JLOG(pJournal_.debug()) << "Got tx " << txID;

        bool checkSignature = true;
        // A cluster peer is known by its secp256k1 node key, which stands in for no uov
        // signature: a transaction that signs with a uov reference is checked whatever the peer.
        if (cluster() && stx->pqKeyReferences().empty())
        {
            if (!m->has_deferred() || !m->deferred())
            {
                // Skip local checks if a server we trust
                // put the transaction in its open ledger
                flags |= HashRouterFlags::TRUSTED;
            }

            // for non-validator nodes only -- localPublicKey is set for
            // validators only
            if (!app_.getValidationPublicKey())
            {
                // For now, be paranoid and have each validator
                // check each transaction, regardless of source
                checkSignature = false;
            }
        }

        if (app_.getLedgerMaster().getValidatedLedgerAge() > 4min)
        {
            JLOG(pJournal_.trace()) << "No new transactions until synchronized";
        }
        else if (app_.getJobQueue().getJobCount(JtTransaction) > app_.config().maxTransactions)
        {
            overlay_.incJqTransOverflow();
            JLOG(pJournal_.info()) << "Transaction queue is full";
        }
        else
        {
            app_.getJobQueue().addJob(
                JtTransaction,
                "RcvCheckTx",
                [weak = std::weak_ptr<PeerImp>(shared_from_this()),
                 flags,
                 checkSignature,
                 batch,
                 stx] {
                    if (auto const peer = weak.lock())
                        peer->checkTransaction(flags, checkSignature, stx, batch);
                });
        }
    }
    catch (std::exception const& ex)
    {
        if (fee_.fee < resource::kFeeInvalidData)
        {
            fee_.update(resource::kFeeInvalidData, "tx invalid");
        }
        JLOG(pJournal_.warn()) << "Transaction invalid: " << strHex(m->rawtransaction())
                               << ". Exception: " << ex.what();
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMGetLedger> const& m)
{
    auto const badData = [&](std::string const& msg) {
        fee_.update(resource::kFeeInvalidData, "get_ledger " + msg);
        JLOG(pJournal_.warn()) << "TMGetLedger: " << msg;
    };
    auto const itype{m->itype()};

    // Verify ledger info type
    if (itype < protocol::liBASE || itype > protocol::liTS_CANDIDATE)
    {
        badData("Invalid ledger info type");
        return;
    }

    auto const ltype = [&m] -> std::optional<::protocol::TMLedgerType> {
        if (m->has_ltype())
            return m->ltype();
        return std::nullopt;
    }();

    if (itype == protocol::liTS_CANDIDATE)
    {
        if (!m->has_ledgerhash())
        {
            badData("Invalid TX candidate set, missing TX set hash");
            return;
        }
    }
    else if (
        !m->has_ledgerhash() && !m->has_ledgerseq() && (!ltype || *ltype != protocol::ltCLOSED))
    {
        badData("Invalid request");
        return;
    }

    // Verify ledger type
    if (ltype && (*ltype < protocol::ltACCEPTED || *ltype > protocol::ltCLOSED))
    {
        badData("Invalid ledger type");
        return;
    }

    // Verify ledger hash
    if (m->has_ledgerhash() && !parseHash(m->ledgerhash()))
    {
        badData("Invalid ledger hash");
        return;
    }

    // Verify ledger sequence
    if (m->has_ledgerseq())
    {
        auto const ledgerSeq{m->ledgerseq()};

        // Check if within a reasonable range
        using namespace std::chrono_literals;
        if (app_.getLedgerMaster().getValidatedLedgerAge() <= 10s &&
            ledgerSeq > app_.getLedgerMaster().getValidLedgerIndex() + 10)
        {
            // A relay judges the sequence by its own validated ledger, so one ahead of this node
            // passes on requests this node finds out of range.
            if (m->has_requestcookie())
            {
                JLOG(pJournal_.debug()) << "TMGetLedger: relayed request for ledger sequence "
                                        << ledgerSeq << " out of range";
                return;
            }
            badData("Invalid ledger sequence " + std::to_string(ledgerSeq));
            return;
        }
    }

    // Verify ledger node counts. Full parsing of the node IDs is deferred to the job, so the I/O
    // thread is not burdened with SHAMapNodeID deserialization for every TMGetLedger message.
    if (itype != protocol::liBASE)
    {
        if (m->nodeids_size() <= 0)
        {
            badData("Invalid ledger node IDs");
            return;
        }

        // Also dropped before parsing (see MessageLimits); this is a backstop.
        if (m->nodeids_size() > tuning::kHardMaxReplyNodes)
        {
            badData(
                "Requested number of ledger node IDs must be less than or equal to " +
                std::to_string(tuning::kHardMaxReplyNodes));
            return;
        }
    }
    else if (m->nodeids_size() > 0 && !m->has_requestcookie())
    {
        // A request for a ledger's header names no nodes. A relayed one is not charged, as an older
        // relay forwards its requester's node IDs unchanged; they are never read.
        badData("Ledger base request lists node IDs");
        return;
    }

    // Verify query type
    if (m->has_querytype() && m->querytype() != protocol::qtINDIRECT)
    {
        badData("Invalid query type");
        return;
    }

    // Verify query depth
    if (m->has_querydepth())
    {
        if (m->querydepth() > tuning::kMaxQueryDepth || itype == protocol::liBASE)
        {
            badData("Invalid query depth");
            return;
        }
    }

    // A relayed request skips the per-request charge, which its relay charged its origin. Any peer
    // can set the cookie, so it pays a minimum instead, more for more node IDs, admitted and
    // charged before it takes a job so a peer past its allowance takes none. processLedgerRequest
    // also charges by reply size.
    if (m->has_requestcookie())
    {
        auto const listed{
            itype == protocol::liBASE ? std::size_t{}
                                      : std::min(
                                            static_cast<std::size_t>(m->nodeids_size()),
                                            static_cast<std::size_t>(tuning::kSoftMaxReplyNodes)),
        };
        auto const fee{computeRelayedRequestFee(listed)};
        if (!admitRelayedRequest(fee))
        {
            JLOG(pJournal_.debug()) << "TMGetLedger: relayed requests are over their allowance";
            return;
        }
        charge(fee, "TMGetLedger: relayed request minimum");
    }

    // Queue a job to process the request.
    std::weak_ptr<PeerImp> const weak = shared_from_this();
    app_.getJobQueue().addJob(JtLedgerReq, "RcvGetLedger", [weak, m, itype] {
        auto const peer = weak.lock();
        if (!peer)
            return;

        // Replies served since this relayed request was admitted may have used up the allowance.
        // It has paid its minimum, so it is dropped without a further charge.
        if (m->has_requestcookie() && !peer->hasRelayedAllowance())
        {
            JLOG(peer->pJournal_.debug())
                << "TMGetLedger: relayed requests went over their allowance while queued";
            return;
        }

        std::vector<SHAMapNodeID> nodeIDs;
        bool tooManyNodeIds = false;
        // A node ID listed more than once is served once.
        auto repeats = RepeatFilter<SHAMapNodeID, std::set<SHAMapNodeID>>{};
        if (itype != protocol::liBASE)
        {
            nodeIDs.reserve(std::min(m->nodeids_size(), tuning::kSoftMaxReplyNodes));
            // Counts every node ID read, including those listed more than once.
            auto scanned = std::size_t{};
            for (auto const& nodeId : m->nodeids())
            {
                if (scanned == static_cast<std::size_t>(tuning::kSoftMaxReplyNodes))
                {
                    // The peer requested too many node IDs. Continue processing the received node
                    // IDs up to the limit. If the request is legitimate then at least they will get
                    // a response and won't have to resend these nodes in their next request.
                    tooManyNodeIds = true;
                    break;
                }
                auto parsed = deserializeSHAMapNodeID(nodeId);
                if (!parsed)
                {
                    peer->charge(resource::kFeeInvalidData, "TMGetLedger: Invalid node ID");
                    return;
                }
                ++scanned;
                if (repeats.insert(*parsed))
                    nodeIDs.push_back(*parsed);
            }
        }

        // A relayed request is not charged for too many node IDs or for repeats, which an older
        // relay forwards unchanged; it paid the relayed minimum before the job was queued.
        if (!m->has_requestcookie())
        {
            if (tooManyNodeIds)
                peer->charge(resource::kFeeModerateBurdenPeer, "TMGetLedger: too many node IDs");
            if (repeats.hasRepeats())
                peer->charge(resource::kFeeUselessData, "TMGetLedger: duplicate node IDs");
        }

        // Reduce the request to the node IDs served, so a relay forwards no excess or repeats.
        if (tooManyNodeIds || repeats.hasRepeats())
        {
            m->clear_nodeids();
            for (auto const& nodeID : nodeIDs)
                m->add_nodeids(nodeID.getRawString());
        }
        // A relayed request paid its minimum before the job was queued. processLedgerRequest also
        // charges by reply size.
        if (!m->has_requestcookie())
            peer->charge(resource::kFeeModerateBurdenPeer, "TMGetLedger: get ledger request");

        peer->processLedgerRequest(m, std::move(nodeIDs));
    });
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMProofPathRequest> const& m)
{
    JLOG(pJournal_.trace()) << "onMessage, TMProofPathRequest";
    if (!ledgerReplayEnabled_)
    {
        fee_.update(resource::kFeeMalformedRequest, "proof_path_request disabled");
        return;
    }

    fee_.update(resource::kFeeModerateBurdenPeer, "received a proof path request");
    if (isSendQueueBusy())
    {
        JLOG(pJournal_.debug()) << "TMProofPathRequest: Large send queue";
        return;
    }

    std::weak_ptr<PeerImp> const weak = shared_from_this();
    app_.getJobQueue().addJob(JtReplayReq, "RcvProofPReq", [weak, m] {
        if (auto const peer = weak.lock())
        {
            // Checked again here, since the queue may have filled while this job waited.
            if (peer->isSendQueueBusy())
            {
                JLOG(peer->pJournal_.debug()) << "processProofPathRequest: Large send queue";
                return;
            }

            auto const reply = peer->ledgerReplayMsgHandler_.processProofPathRequest(m);
            if (reply.has_error())
            {
                if (reply.error() == protocol::TMReplyError::reBAD_REQUEST)
                {
                    peer->charge(resource::kFeeMalformedRequest, "proof_path_request");
                }
                else
                {
                    peer->charge(resource::kFeeRequestNoReply, "proof_path_request");
                }
            }
            else
            {
                peer->send(std::make_shared<Message>(reply, protocol::mtPROOF_PATH_RESPONSE));
            }
        }
    });
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMProofPathResponse> const& m)
{
    if (!ledgerReplayEnabled_)
    {
        fee_.update(resource::kFeeMalformedRequest, "proof_path_response disabled");
        return;
    }

    switch (ledgerReplayMsgHandler_.processProofPathResponse(m))
    {
        case ReplayMsgStatus::Ok:
            break;
        case ReplayMsgStatus::BadData:
            fee_.update(resource::kFeeInvalidData, "proof_path_response");
            break;
        case ReplayMsgStatus::Malformed:
            fee_.update(resource::kFeeMalformedData, "proof_path_response malformed");
            break;
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMReplayDeltaRequest> const& m)
{
    JLOG(pJournal_.trace()) << "onMessage, TMReplayDeltaRequest";
    if (!ledgerReplayEnabled_)
    {
        fee_.update(resource::kFeeMalformedRequest, "replay_delta_request disabled");
        return;
    }

    fee_.fee = resource::kFeeModerateBurdenPeer;
    if (isSendQueueBusy())
    {
        JLOG(pJournal_.debug()) << "TMReplayDeltaRequest: Large send queue";
        return;
    }

    std::weak_ptr<PeerImp> const weak = shared_from_this();
    app_.getJobQueue().addJob(JtReplayReq, "RcvReplDReq", [weak, m] {
        if (auto const peer = weak.lock())
        {
            // Checked again here, since the queue may have filled while this job waited.
            if (peer->isSendQueueBusy())
            {
                JLOG(peer->pJournal_.debug()) << "processReplayDeltaRequest: Large send queue";
                return;
            }

            auto const reply = peer->ledgerReplayMsgHandler_.processReplayDeltaRequest(m);
            if (reply.has_error())
            {
                if (reply.error() == protocol::TMReplyError::reBAD_REQUEST)
                {
                    peer->charge(resource::kFeeMalformedRequest, "replay_delta_request");
                }
                else
                {
                    peer->charge(resource::kFeeRequestNoReply, "replay_delta_request");
                }
            }
            else
            {
                peer->send(std::make_shared<Message>(reply, protocol::mtREPLAY_DELTA_RESPONSE));
            }
        }
    });
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMReplayDeltaResponse> const& m)
{
    if (!ledgerReplayEnabled_)
    {
        fee_.update(resource::kFeeMalformedRequest, "replay_delta_response disabled");
        return;
    }

    switch (ledgerReplayMsgHandler_.processReplayDeltaResponse(m))
    {
        case ReplayMsgStatus::Ok:
            break;
        case ReplayMsgStatus::BadData:
            fee_.update(resource::kFeeInvalidData, "replay_delta_response");
            break;
        case ReplayMsgStatus::Malformed:
            fee_.update(resource::kFeeMalformedData, "replay_delta_response malformed");
            break;
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMLedgerData> const& m)
{
    auto const badData = [&](std::string const& msg) {
        fee_.update(resource::kFeeInvalidData, msg);
        JLOG(pJournal_.warn()) << "TMLedgerData: " << msg;
    };

    // Verify ledger hash
    auto const parsedLedgerHash{parseHash(m->ledgerhash())};
    if (!parsedLedgerHash)
    {
        badData("Invalid ledger hash");
        return;
    }

    // Verify ledger sequence
    {
        auto const ledgerSeq{m->ledgerseq()};
        if (m->type() == protocol::liTS_CANDIDATE)
        {
            if (ledgerSeq != 0)
            {
                badData("Invalid ledger sequence " + std::to_string(ledgerSeq));
                return;
            }
        }
        else
        {
            // Check if within a reasonable range. Each node judges that by its own validated
            // ledger, so a relay may pass on data out of range here: dropped, but not charged.
            using namespace std::chrono_literals;
            if (app_.getLedgerMaster().getValidatedLedgerAge() <= 10s &&
                ledgerSeq > app_.getLedgerMaster().getValidLedgerIndex() + 10)
            {
                JLOG(pJournal_.debug())
                    << "TMLedgerData: ledger sequence " << ledgerSeq << " out of range";
                return;
            }
        }
    }

    // Verify ledger info type
    if (m->type() < protocol::liBASE || m->type() > protocol::liTS_CANDIDATE)
    {
        badData("Invalid ledger info type");
        return;
    }

    // Verify reply error
    if (m->has_error() &&
        (m->error() < protocol::reNO_LEDGER || m->error() > protocol::reBAD_REQUEST))
    {
        badData("Invalid reply error");
        return;
    }

    // Verify ledger nodes. Too many are also dropped before parsing (see MessageLimits).
    if (m->nodes_size() <= 0 || m->nodes_size() > tuning::kHardMaxReplyNodes)
    {
        badData("Invalid Ledger/TXset nodes " + std::to_string(m->nodes_size()));
        return;
    }

    auto const ledgerHash = *parsedLedgerHash;

    // If there is a request cookie, attempt to relay the message.
    if (m->has_requestcookie())
    {
        // Pass on only a reply to a request this node relayed to this peer.
        using Answer = PeerRequests<RelayedRequest>::Answer;
        auto const requester{m->requestcookie()};
        auto const request = RelayedRequest{requester, ledgerHash, m->type()};
        // Its size as it arrived, which counts the fields its parse discarded, as the sender's
        // charge for it does.
        auto const bytes{inboundBytes(*m)};

        // This peer charged this node for a reply to a request it relayed, even a late one. The
        // reply stops counting as a full-size reply and its charge is added in one step under the
        // balance's lock, so no request is recorded between the two.
        auto const answer = [&] {
            auto balance{relayedBalance_.lock()};
            auto const taken{relayedRequests_.take(request)};
            if (taken != Answer::Unrequested)
                balance->add(computeReplyBytesFee(bytes).cost(), stopwatch().now());
            return taken;
        }();

        if (answer != Answer::Awaited)
        {
            chargeUnawaitedLedgerData(answer == Answer::Late, bytes, "relayed ledger data");
            return;
        }

        if (auto const peer = overlay_.findPeerByShortID(requester))
        {
            // A reply over kMaxRelayedReplyBytes as parsed is not passed on, so it never fills the
            // requester's queue; see kMaxRelayedReplyBytes for who is charged.
            auto const droppedOversizedReply = [&](std::string_view const when) {
                auto const replyBytes{Message::totalSize(*m)};
                if (replyBytes <= tuning::kMaxRelayedReplyBytes)
                    return false;

                JLOG(pJournal_.debug()) << "TMLedgerData: dropping relayed reply of " << replyBytes
                                        << " bytes " << when;
                peer->charge(
                    computeReplyBytesFee(tuning::kSoftMaxReplyBytes),
                    "TMLedgerData: oversized relayed reply");
                return true;
            };

            // Only a reply over the cap as received can be over it as parsed.
            if (bytes > tuning::kMaxRelayedReplyBytes && droppedOversizedReply("before rewriting"))
                return;

            // A reply the requester has no room for is dropped, and the requester asks again.
            if (isSendQueueBusyFor(*peer, m->type()))
            {
                JLOG(pJournal_.debug()) << "TMLedgerData: requester's send queue is busy";
                return;
            }

            m->clear_requestcookie();

            // If the original requester doesn't support the new depth-based format, rewrite any
            // nodes that use it back to the legacy nodeid format before relaying. Once all nodes
            // have upgraded, the old protocol version and this code can be removed. Make sure that
            // the format of the nodes is consistent - either all use the legacy format or the new
            // format, unless it is liBASE data in which case none of these fields should be set.
            auto const peerSupportsNodeDepth =
                peer->supportsFeature(ProtocolFeature::LedgerNodeDepth);
            enum class MessageType { Unknown, Base, Legacy, Depth };
            MessageType messageType = MessageType::Unknown;
            bool rewritten{};
            for (int i = 0; i < m->nodes_size(); ++i)
            {
                auto* ledgerNode = m->mutable_nodes(i);

                // All nodes should have non-empty data. The field is required so we don't need to
                // check for presence first.
                if (ledgerNode->nodedata().empty())
                {
                    badData(
                        "Received node with empty data while relaying ledger data for " +
                        to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                    return;
                }

                MessageType msgType = MessageType::Unknown;
                if (m->type() == protocol::liBASE)
                {
                    if (ledgerNode->has_nodeid() || ledgerNode->has_id() || ledgerNode->has_depth())
                    {
                        badData(
                            "Received liBASE message with node reference while relaying ledger "
                            "data for " +
                            to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                        return;
                    }
                    msgType = MessageType::Base;
                }
                else
                {
                    msgType = ledgerNode->has_nodeid() ? MessageType::Legacy : MessageType::Depth;
                }
                if (messageType != MessageType::Unknown && messageType != msgType)
                {
                    badData(
                        "Received mixed mode message while relaying ledger data for " +
                        to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                    return;
                }
                messageType = msgType;

                if (peerSupportsNodeDepth || msgType != MessageType::Depth)
                    continue;

                SOMETIMES(
                    !peerSupportsNodeDepth,
                    "xrpl::PeerImp : relaying depth-format ledger data to pre-2.3 peer");
                switch (ledgerNode->reference_case())
                {
                    case protocol::TMLedgerNode::kId: {
                        // We can directly copy the `id` field, because it uses the same wire format
                        // as the legacy `nodeid` field.
                        REACHABLE("xrpl::PeerImp : relay downgrade id to nodeid");
                        ledgerNode->set_nodeid(ledgerNode->id());
                        ledgerNode->clear_id();
                        break;
                    }
                    case protocol::TMLedgerNode::kDepth: {
                        // We need to regenerate the node ID from the node data and depth.
                        auto const treeNode = getTreeNode(ledgerNode->nodedata());
                        if (!treeNode)
                        {
                            badData(
                                "Unable to get tree node while relaying ledger data for " +
                                to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                            return;
                        }

                        auto const nodeID = getSHAMapNodeID(*ledgerNode, *treeNode);
                        if (!nodeID)
                        {
                            badData(
                                "Unable to get node ID while relaying ledger data for " +
                                to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                            return;
                        }

                        REACHABLE("xrpl::PeerImp : relay downgrade depth to nodeid");
                        ledgerNode->set_nodeid(nodeID->getRawString());
                        ledgerNode->clear_depth();
                        rewritten = true;
                        break;
                    }
                    default: {
                        SOMETIMES(true, "xrpl::PeerImp : relay node has empty reference");
                        badData(
                            "Empty node reference while relaying ledger data for " +
                            to_string(ledgerHash) + " to peer " + std::to_string(peer->id()));
                        return;
                    }
                }
            }

            // Rewriting depths as node IDs for a requester without LedgerNodeDepth grows the
            // reply, so a rewritten reply is checked again.
            if (rewritten && droppedOversizedReply("after rewriting depths as node IDs"))
                return;

            // Other peers' relays may fill the queue after the busy check above; sendRelayed then
            // drops the reply rather than fail the requester.
            auto const message{std::make_shared<Message>(*m, protocol::mtLEDGER_DATA)};
            if (!peer->sendRelayed(message))
                return;

            // Charge the requester as this node was charged, up to a full-size reply's charge.
            auto const chargedBytes{std::min(message->getBufferSize(), tuning::kSoftMaxReplyBytes)};
            if (auto const fee{computeReplyBytesFee(chargedBytes)}; fee.cost() > 0)
                peer->charge(fee, "TMLedgerData: relayed reply");
        }
        else
        {
            JLOG(pJournal_.info()) << "Unable to route TX/ledger data reply";
        }
        return;
    }

    // Otherwise check if received data for a candidate transaction set
    if (m->type() == protocol::liTS_CANDIDATE)
    {
        // Data for a set not being acquired is dropped before it takes one of this peer's jobs.
        if (!app_.getInboundTransactions().isAcquiring(ledgerHash))
        {
            JLOG(pJournal_.debug()) << "TMLedgerData: transaction set not being acquired";
            return;
        }

        // Data answering a request made of this peer is queued past the job limit; see
        // kMaxTxSetDataJobsPerPeer.
        bool const requested{consumeTxSetRequest(*this, ledgerHash)};
        if (!requested && txSetDataJobs_.load() >= tuning::kMaxTxSetDataJobsPerPeer)
        {
            JLOG(pJournal_.debug()) << "TMLedgerData: too many transaction set jobs";
            return;
        }

        addCountedJob(
            &PeerImp::txSetDataJobs_,
            JtTxnData,
            "RcvPeerData",
            [ledgerHash, m, requested](auto const& that) {
                that->app_.getInboundTransactions().gotData(ledgerHash, that, m, requested);
            });
        return;
    }

    // Consume the message
    app_.getInboundLedgers().gotLedgerData(ledgerHash, shared_from_this(), m);
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMProposeSet> const& m)
{
    protocol::TMProposeSet const& set = *m;

    auto const sig = makeSlice(set.signature());

    // Preliminary check for the validity of the key and the signature.
    if (!detail::proposalKeyAndSignatureValid(
            makeSlice(set.nodepubkey()), sig, app_.getLedgerMaster().getValidatedRules()))
    {
        JLOG(pJournal_.warn()) << "Proposal: malformed";
        fee_.update(resource::kFeeInvalidSignature, " invalid signature size for key type");
        return;
    }

    auto const parsedProposeHash{parseHash(set.currenttxhash())};
    auto const parsedPrevLedger{parseHash(set.previousledger())};
    if (!parsedProposeHash || !parsedPrevLedger)
    {
        JLOG(pJournal_.warn()) << "Proposal: malformed";
        fee_.update(resource::kFeeMalformedRequest, "bad hashes");
        return;
    }

    PublicKey const publicKey{makeSlice(set.nodepubkey())};

    // A uov validator reference verifies with the key form of the manifest
    // that names it, held by this server. It can arrive before that manifest,
    // so a reference with no current manifest is dropped without a charge and
    // is not relayed. When the manifest is stored in the last validated
    // ledger, a job applies it and a later message verifies.
    std::shared_ptr<Blob const> keyForm;
    if (pq::isValidatorReference(publicKey.slice()))
    {
        keyForm = validatorKeyForm(publicKey);
        if (!keyForm)
        {
            JLOG(pJournal_.debug()) << "Proposal: no current manifest for the uov reference";
            return;
        }
    }

    // RH TODO: when isTrusted = false we should probably also cache a key
    // suppression for 30 seconds to avoid doing a relatively expensive lookup
    // every time a spam packet is received
    // The signer's master key if the signer is trusted, unset otherwise.
    auto const trustedMaster = app_.getValidators().getTrustedKey(publicKey);
    bool const isTrusted = trustedMaster.has_value();

    // If the operator has specified that untrusted proposals be dropped then
    // this happens here I.e. before further wasting CPU verifying the signature
    // of an untrusted key
    if (!isTrusted)
    {
        // report untrusted proposal messages
        overlay_.reportInboundTraffic(
            TrafficCount::Category::ProposalUntrusted, Message::messageSize(*m));

        if (app_.config().relayUntrustedProposals == -1)
            return;
    }

    UInt256 const proposeHash = *parsedProposeHash;
    UInt256 const prevLedger = *parsedPrevLedger;

    NetClock::time_point const closeTime{NetClock::duration{set.closetime()}};

    UInt256 const suppression = proposalUniqueId(
        proposeHash, prevLedger, set.proposeseq(), closeTime, publicKey.slice(), sig);

    if (auto [added, relayed] = app_.getHashRouter().addSuppressionPeerWithStatus(suppression, id_);
        !added)
    {
        // Count unique messages (Slots has it's own 'HashRouter'), which a peer
        // receives within IDLED seconds since the message has been relayed.
        if (relayed && (stopwatch().now() - *relayed) < reduce_relay::kIdled)
            overlay_.updateSlotAndSquelch(suppression, publicKey, id_, protocol::mtPROPOSE_LEDGER);

        // report duplicate proposal messages
        overlay_.reportInboundTraffic(
            TrafficCount::Category::ProposalDuplicate, Message::messageSize(*m));

        JLOG(pJournal_.trace()) << "Proposal: duplicate";

        return;
    }

    if (!isTrusted)
    {
        if (tracking_.load() == Tracking::Diverged)
        {
            JLOG(pJournal_.debug()) << "Proposal: Dropping untrusted (peer divergence)";
            return;
        }

        if (!cluster() && app_.getFeeTrack().isLoadedLocal())
        {
            JLOG(pJournal_.debug()) << "Proposal: Dropping untrusted (load)";
            return;
        }
    }

    JLOG(pJournal_.trace()) << "Proposal: " << (isTrusted ? "trusted" : "untrusted");

    auto const proposal = RCLCxPeerPos(
        publicKey,
        sig,
        suppression,
        RCLCxPeerPos::Proposal{
            prevLedger,
            set.proposeseq(),
            proposeHash,
            closeTime,
            app_.getTimeKeeper().closeTime(),
            signerNodeID(
                publicKey,
                trustedMaster,
                [this](PublicKey const& pk) {
                    return app_.getValidatorManifests().getMasterKey(pk);
                })},
        std::move(keyForm));

    std::weak_ptr<PeerImp> const weak = shared_from_this();
    app_.getJobQueue().addJob(
        isTrusted ? JtProposalT : JtProposalUt, "checkPropose", [weak, isTrusted, m, proposal] {
            if (auto const peer = weak.lock())
                peer->checkPropose(isTrusted, m, proposal);
        });
}

std::shared_ptr<Blob const>
PeerImp::validatorKeyForm(PublicKey const& pk)
{
    auto& manifests = app_.getValidatorManifests();
    if (!pq::isValidatorReference(pk.slice()))
        return manifests.getSigningKeyForm(pk);

    if (auto form = manifests.getSigningKeyForm(pk))
        return form;

    // On a miss the lookup adds a job that reads the ledger; this message is dropped.
    return overlay_.manifestLookup().keyFromLedger(
        pk,
        app_.getLedgerMaster().getValidatedLedger(),
        manifests,
        app_.getValidators(),
        app_.getJobQueue());
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMStatusChange> const& m)
{
    JLOG(pJournal_.trace()) << "Status: Change";

    if (!m->has_networktime())
        m->set_networktime(app_.getTimeKeeper().now().time_since_epoch().count());

    {
        std::scoped_lock const sl(recentLock_);
        if (!lastStatus_.has_newstatus() || m->has_newstatus())
        {
            lastStatus_ = *m;
        }
        else
        {
            // preserve old status
            protocol::NodeStatus const status = lastStatus_.newstatus();
            lastStatus_ = *m;
            m->set_newstatus(status);
        }
    }

    if (m->newevent() == protocol::neLOST_SYNC)
    {
        bool outOfSync{false};
        {
            // Operations on closedLedgerHash_ and previousLedgerHash_ must be
            // guarded by recentLock_.
            std::scoped_lock const sl(recentLock_);
            if (!closedLedgerHash_.isZero())
            {
                outOfSync = true;
                closedLedgerHash_.zero();
            }
            previousLedgerHash_.zero();
        }
        if (outOfSync)
        {
            JLOG(pJournal_.debug()) << "Status: Out of sync";
        }
        return;
    }

    {
        UInt256 closedLedgerHash{};
        auto const closed{parseHash(m->ledgerhash())};

        {
            // Operations on closedLedgerHash_ and previousLedgerHash_ must be
            // guarded by recentLock_.
            std::scoped_lock const sl(recentLock_);
            if (closed)
            {
                closedLedgerHash_ = *closed;
                closedLedgerHash = closedLedgerHash_;
                addLedger(closedLedgerHash, sl);
            }
            else
            {
                closedLedgerHash_.zero();
            }

            if (auto const previous{parseHash(m->ledgerhashprevious())})
            {
                previousLedgerHash_ = *previous;
                addLedger(previousLedgerHash_, sl);
            }
            else
            {
                previousLedgerHash_.zero();
            }
        }
        if (closed)
        {
            JLOG(pJournal_.debug()) << "LCL is " << closedLedgerHash;
        }
        else
        {
            JLOG(pJournal_.debug()) << "Status: No ledger";
        }
    }

    if (m->has_firstseq() && m->has_lastseq())
    {
        std::scoped_lock const sl(recentLock_);

        minLedger_ = m->firstseq();
        maxLedger_ = m->lastseq();

        if ((maxLedger_ < minLedger_) || (minLedger_ == 0) || (maxLedger_ == 0))
            minLedger_ = maxLedger_ = 0;
    }

    if (m->has_ledgerseq() && app_.getLedgerMaster().getValidatedLedgerAge() < 2min)
    {
        checkTracking(m->ledgerseq(), app_.getLedgerMaster().getValidLedgerIndex());
    }

    app_.getOPs().pubPeerStatus([m, this] -> json::Value {
        json::Value j = json::ValueType::Object;

        if (m->has_newstatus())
        {
            switch (m->newstatus())
            {
                case protocol::nsCONNECTING:
                    j[jss::status] = "CONNECTING";
                    break;
                case protocol::nsCONNECTED:
                    j[jss::status] = "CONNECTED";
                    break;
                case protocol::nsMONITORING:
                    j[jss::status] = "MONITORING";
                    break;
                case protocol::nsVALIDATING:
                    j[jss::status] = "VALIDATING";
                    break;
                case protocol::nsSHUTTING:
                    j[jss::status] = "SHUTTING";
                    break;
            }
        }

        if (m->has_newevent())
        {
            switch (m->newevent())
            {
                case protocol::neCLOSING_LEDGER:
                    j[jss::action] = "CLOSING_LEDGER";
                    break;
                case protocol::neACCEPTED_LEDGER:
                    j[jss::action] = "ACCEPTED_LEDGER";
                    break;
                case protocol::neSWITCHED_LEDGER:
                    j[jss::action] = "SWITCHED_LEDGER";
                    break;
                case protocol::neLOST_SYNC:
                    j[jss::action] = "LOST_SYNC";
                    break;
            }
        }

        if (m->has_ledgerseq())
        {
            j[jss::ledger_index] = m->ledgerseq();
        }

        if (m->has_ledgerhash())
        {
            UInt256 closedLedgerHash{};
            {
                std::scoped_lock const sl(recentLock_);
                closedLedgerHash = closedLedgerHash_;
            }
            j[jss::ledger_hash] = to_string(closedLedgerHash);
        }

        if (m->has_networktime())
        {
            j[jss::date] = json::UInt(m->networktime());
        }

        if (m->has_firstseq() && m->has_lastseq())
        {
            j[jss::ledger_index_min] = json::UInt(m->firstseq());
            j[jss::ledger_index_max] = json::UInt(m->lastseq());
        }

        return j;
    });
}

void
PeerImp::checkTracking(std::uint32_t validationSeq)
{
    std::uint32_t serverSeq = 0;
    {
        // Extract the sequence number of the highest
        // ledger this peer has
        std::scoped_lock const sl(recentLock_);

        serverSeq = maxLedger_;
    }
    if (serverSeq != 0)
    {
        // Compare the peer's ledger sequence to the
        // sequence of a recently-validated ledger
        checkTracking(serverSeq, validationSeq);
    }
}

void
PeerImp::checkTracking(std::uint32_t seq1, std::uint32_t seq2)
{
    std::uint32_t const diff = std::max(seq1, seq2) - std::min(seq1, seq2);

    if (diff < tuning::kConvergedLedgerLimit)
    {
        // The peer's ledger sequence is close to the validation's
        tracking_ = Tracking::Converged;
    }

    if ((diff > tuning::kDivergedLedgerLimit) && (tracking_.load() != Tracking::Diverged))
    {
        // The peer's ledger sequence is way off the validation's
        std::scoped_lock const sl(recentLock_);

        tracking_ = Tracking::Diverged;
        trackingTime_ = ClockType::now();
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMHaveTransactionSet> const& m)
{
    auto const parsedHash{parseHash(m->hash())};
    if (!parsedHash)
    {
        fee_.update(resource::kFeeMalformedRequest, "bad hash");
        return;
    }

    UInt256 const hash = *parsedHash;

    if (m->status() == protocol::tsHAVE)
    {
        std::scoped_lock const sl(recentLock_);

        if (std::ranges::find(recentTxSets_, hash) != recentTxSets_.end())
        {
            fee_.update(resource::kFeeUselessData, "duplicate (tsHAVE)");
            return;
        }

        recentTxSets_.push_back(hash);
    }
}

void
PeerImp::onValidatorListMessage(
    std::string const& messageType,
    std::string const& manifest,
    std::uint32_t version,
    std::vector<ValidatorBlobInfo> const& blobs)
{
    // If there are no blobs, the message is malformed (possibly because of
    // ValidatorList class rules), so charge accordingly and skip processing.
    if (blobs.empty())
    {
        JLOG(pJournal_.warn()) << "Ignored malformed " << messageType;
        // This shouldn't ever happen with a well-behaved peer
        fee_.update(resource::kFeeHeavyBurdenPeer, "no blobs");
        return;
    }

    // Reject oversized manifests before hashing or applying the message.
    // The bound is that of a manifest with a uov key: applyLists holds a manifest to the
    // bound of one with no uov key while QuantumUOV is not enabled.
    if (manifest.size() > kMaxManifestBase64 ||
        std::ranges::any_of(blobs, [](ValidatorBlobInfo const& b) {
            return b.manifest && b.manifest->size() > kMaxManifestBase64;
        }))
    {
        JLOG(pJournal_.warn()) << "Ignored " << messageType << " with oversized manifest";
        fee_.update(resource::kFeeMalformedData, "oversized manifest");
        return;
    }

    auto const hash = sha512Half(manifest, blobs, version);

    JLOG(pJournal_.debug()) << "Received " << messageType;

    if (!app_.getHashRouter().addSuppressionPeer(hash, id_))
    {
        JLOG(pJournal_.debug()) << messageType << ": received duplicate " << messageType;
        // Charging this fee here won't hurt the peer in the normal
        // course of operation (ie. refresh every 5 minutes), but
        // will add up if the peer is misbehaving.
        fee_.update(resource::kFeeUselessData, "duplicate");
        return;
    }

    auto const applyResult = app_.getValidators().applyListsAndBroadcast(
        app_.getLedgerMaster().getValidatedRules(),
        manifest,
        version,
        blobs,
        remoteAddress_.toString(),
        hash,
        app_.getOverlay(),
        app_.getHashRouter(),
        app_.getOPs());

    // Save new revocations to the wallet DB
    if (!applyResult.revocations.empty())
    {
        try
        {
            auto db = app_.getWalletDB().checkoutDb();
            for (auto const& revocation : applyResult.revocations)
                addPublisherManifest(*db, revocation);
        }
        catch (std::exception const& e)
        {
            JLOG(pJournal_.error()) << "Failed to save publisher revocation: " << e.what();
        }
    }

    JLOG(pJournal_.debug()) << "Processed " << messageType << " version " << version << " from "
                            << (applyResult.publisherKey ? strHex(*applyResult.publisherKey)
                                                         : "unknown or invalid publisher")
                            << " with best result " << to_string(applyResult.bestDisposition());

    // Act based on the best result
    switch (applyResult.bestDisposition())
    {
        // New list
        case ListDisposition::Accepted:
        // Newest list is expired, and that needs to be broadcast, too
        case ListDisposition::Expired:
        // Future list
        case ListDisposition::Pending: {
            std::scoped_lock<std::mutex> const sl(recentLock_);

            XRPL_ASSERT(
                applyResult.publisherKey,
                "xrpl::PeerImp::onValidatorListMessage : publisher key is "
                "set");
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access) assert above
            auto const& pubKey = *applyResult.publisherKey;
#ifndef NDEBUG
            if (auto const iter = publisherListSequences_.find(pubKey);
                iter != publisherListSequences_.end())
            {
                XRPL_ASSERT(
                    iter->second < applyResult.sequence,
                    "xrpl::PeerImp::onValidatorListMessage : lower sequence");
            }
#endif
            publisherListSequences_[pubKey] = applyResult.sequence;
        }
        break;
        // NOLINTNEXTLINE(bugprone-branch-clone): identical to the next branch only in Release
        case ListDisposition::SameSequence:
        case ListDisposition::KnownSequence:
#ifndef NDEBUG
        {
            std::scoped_lock<std::mutex> const sl(recentLock_);
            XRPL_ASSERT(
                applyResult.sequence && applyResult.publisherKey,
                "xrpl::PeerImp::onValidatorListMessage : nonzero sequence "
                "and set publisher key");
            XRPL_ASSERT(
                publisherListSequences_[*applyResult.publisherKey] <= applyResult.sequence,
                "xrpl::PeerImp::onValidatorListMessage : maximum sequence");
        }
#endif  // !NDEBUG

        break;
        case ListDisposition::Stale:
        case ListDisposition::Kept:
        case ListDisposition::Untrusted:
        case ListDisposition::Invalid:
        case ListDisposition::UnsupportedVersion:
            break;
        // LCOV_EXCL_START
        default:
            UNREACHABLE(
                "xrpl::PeerImp::onValidatorListMessage : invalid best list "
                "disposition");
            // LCOV_EXCL_STOP
    }

    // Charge based on the worst result
    switch (applyResult.worstDisposition())
    {
        case ListDisposition::Accepted:
        case ListDisposition::Expired:
        case ListDisposition::Pending:
            // No charges for good data
            break;
        case ListDisposition::SameSequence:
        case ListDisposition::KnownSequence:
            // Charging this fee here won't hurt the peer in the normal
            // course of operation (ie. refresh every 5 minutes), but
            // will add up if the peer is misbehaving.
            fee_.update(resource::kFeeUselessData, " duplicate (same_sequence or known_sequence)");
            break;
        case ListDisposition::Stale:
            // There are very few good reasons for a peer to send an
            // old list, particularly more than once.
            fee_.update(resource::kFeeInvalidData, "expired");
            break;
        case ListDisposition::Kept:
            // A list a uov publisher signed, which a peer relays honestly before QuantumUOV.
            break;
        case ListDisposition::Untrusted:
            // Charging this fee here won't hurt the peer in the normal
            // course of operation (ie. refresh every 5 minutes), but
            // will add up if the peer is misbehaving.
            fee_.update(resource::kFeeUselessData, "untrusted");
            break;
        case ListDisposition::Invalid:
            // This shouldn't ever happen with a well-behaved peer
            fee_.update(resource::kFeeInvalidSignature, "invalid list disposition");
            break;
        case ListDisposition::UnsupportedVersion:
            // During a version transition, this may be legitimate.
            // If it happens frequently, that's probably bad.
            fee_.update(resource::kFeeInvalidData, "version");
            break;
        // LCOV_EXCL_START
        default:
            UNREACHABLE(
                "xrpl::PeerImp::onValidatorListMessage : invalid worst list "
                "disposition");
            // LCOV_EXCL_STOP
    }

    // Log based on all the results.
    for (auto const& [disp, count] : applyResult.dispositions)
    {
        switch (disp)
        {
            // New list
            case ListDisposition::Accepted:
                JLOG(pJournal_.debug()) << "Applied " << count << " new " << messageType;
                break;
            // Newest list is expired, and that needs to be broadcast, too
            case ListDisposition::Expired:
                JLOG(pJournal_.debug()) << "Applied " << count << " expired " << messageType;
                break;
            // Future list
            case ListDisposition::Pending:
                JLOG(pJournal_.debug()) << "Processed " << count << " future " << messageType;
                break;
            case ListDisposition::SameSequence:
                JLOG(pJournal_.warn())
                    << "Ignored " << count << " " << messageType << "(s) with current sequence";
                break;
            case ListDisposition::KnownSequence:
                JLOG(pJournal_.warn())
                    << "Ignored " << count << " " << messageType << "(s) with future sequence";
                break;
            case ListDisposition::Stale:
                JLOG(pJournal_.warn()) << "Ignored " << count << "stale " << messageType;
                break;
            case ListDisposition::Kept:
                JLOG(pJournal_.info()) << "Kept " << count << " " << messageType
                                       << "(s) of a uov publisher until QuantumUOV is enabled";
                break;
            case ListDisposition::Untrusted:
                JLOG(pJournal_.warn()) << "Ignored " << count << " untrusted " << messageType;
                break;
            case ListDisposition::UnsupportedVersion:
                JLOG(pJournal_.warn())
                    << "Ignored " << count << "unsupported version " << messageType;
                break;
            case ListDisposition::Invalid:
                JLOG(pJournal_.warn()) << "Ignored " << count << "invalid " << messageType;
                break;
            // LCOV_EXCL_START
            default:
                UNREACHABLE(
                    "xrpl::PeerImp::onValidatorListMessage : invalid list "
                    "disposition");
                // LCOV_EXCL_STOP
        }
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMValidatorListCollection> const& m)
{
    try
    {
        if (m->version() < 2)
        {
            JLOG(pJournal_.debug())
                << "ValidatorListCollection: received invalid validator list "
                   "version "
                << m->version() << " from peer using protocol version " << to_string(protocol_);
            fee_.update(resource::kFeeInvalidData, "wrong version");
            return;
        }
        onValidatorListMessage(
            "ValidatorListCollection", m->manifest(), m->version(), ValidatorList::parseBlobs(*m));
    }
    catch (std::exception const& e)
    {
        JLOG(pJournal_.warn()) << "ValidatorListCollection: Exception, " << e.what();
        using namespace std::string_literals;
        fee_.update(resource::kFeeInvalidData, e.what());
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMValidation> const& packet)
{
    if (packet->validation().size() < tuning::kMinValidationBytes)
    {
        JLOG(pJournal_.warn()) << "Validation: Too small";
        fee_.update(resource::kFeeMalformedRequest, "too small");
        return;
    }

    try
    {
        // The key hashes the raw bytes. So duplicates are checked before any
        // parse.
        auto const key = validationUniqueId(makeSlice(packet->validation()));
        auto const [added, relayed] = app_.getHashRouter().addSuppressionPeerWithStatus(key, id_);

        if (!added)
        {
            // A validation by a uov reference that was dropped below is held,
            // not handled: a copy is checked again, because the manifest or
            // the amendment it waits for can be there now.
            if (!any(app_.getHashRouter().getFlags(key) & HashRouterFlags::HELD))
            {
                onDuplicateValidation(*packet, key, relayed);
                return;
            }
            app_.getHashRouter().clearFlags(key, HashRouterFlags::HELD);
        }

        auto const closeTime = app_.getTimeKeeper().closeTime();
        auto const parsed = deserializeValidation(*packet, key);

        // deserializeValidation already flagged the key and charged this peer.
        if (!parsed)
            return;

        auto const& val = parsed->validation;
        val->setSeen(closeTime);

        if (pq::isValidatorReference(val->getSignerPublic().slice()))
        {
            if (!pq::isEnabled(app_.getLedgerMaster().getValidatedRules()))
            {
                JLOG(pJournal_.debug()) << "Validation: uov reference before featureQuantumUOV";
                fee_.update(resource::kFeeInvalidData, "uov validation");
                app_.getHashRouter().setFlags(key, HashRouterFlags::HELD);
                return;
            }

            // The reference can arrive before the manifest that resolves it,
            // so it is dropped without a charge and is not relayed.
            if (!val->getSigningKeyForm())
            {
                JLOG(pJournal_.debug()) << "Validation: no current manifest for the uov reference";
                app_.getHashRouter().setFlags(key, HashRouterFlags::HELD);
                return;
            }
        }

        // Not flagged bad: whether a validation is current depends on the
        // time, not on its bytes.
        if (!isCurrent(
                app_.getValidations().parms(), closeTime, val->getSignTime(), val->getSeenTime()))
        {
            JLOG(pJournal_.trace()) << "Validation: Not current";
            fee_.update(resource::kFeeUselessData, "not current");
            return;
        }

        queueValidation(val, parsed->trustedMaster.has_value(), key, packet);
    }
    catch (std::exception const& ex)
    {
        JLOG(pJournal_.warn()) << "Exception processing validation: " << ex.what();
        fee_.update(resource::kFeeMalformedRequest, ex.what());
    }
}

void
PeerImp::onDuplicateValidation(
    protocol::TMValidation const& packet,
    UInt256 const& key,
    std::optional<Stopwatch::time_point> const& relayed)
{
    if (any(app_.getHashRouter().getFlags(key) & HashRouterFlags::BAD))
    {
        JLOG(pJournal_.debug()) << "Validation: copy of an invalid validation";
        fee_.update(resource::kFeeInvalidData, "copy of an invalid validation");
        return;
    }

    // A copy that arrives less than kIdled after the relay goes to the
    // squelch slots. They look up the signer by the key.
    if (relayed && (stopwatch().now() - *relayed) < reduce_relay::kIdled)
        overlay_.updateSlotAndSquelch(key, id_, protocol::mtVALIDATION);

    overlay_.reportInboundTraffic(
        TrafficCount::Category::ValidationDuplicate, Message::messageSize(packet));

    JLOG(pJournal_.trace()) << "Validation: duplicate";
}

std::optional<PeerImp::ParsedValidation>
PeerImp::deserializeValidation(protocol::TMValidation const& packet, UInt256 const& key)
{
    JLOG(pJournal_.trace()) << "Validation: parsing";

    try
    {
        ParsedValidation parsed;
        SerialIter sit(makeSlice(packet.validation()));
        parsed.validation = std::make_shared<STValidation>(
            std::ref(sit),
            [this, &parsed](PublicKey const& pk) {
                parsed.trustedMaster = app_.getValidators().getTrustedKey(pk);
                return signerNodeID(pk, parsed.trustedMaster, [this](PublicKey const& signer) {
                    return app_.getValidatorManifests().getMasterKey(signer);
                });
            },
            [this](PublicKey const& pk) { return validatorKeyForm(pk); },
            STValidation::DeserializeOptions{.checkSignature = false});
        return parsed;
    }
    catch (std::exception const& ex)
    {
        // The flag lets copies found later be charged without a second
        // parse.
        app_.getHashRouter().setFlags(key, HashRouterFlags::BAD);
        JLOG(pJournal_.warn()) << "Validation: Exception, " << ex.what();
        fee_.update(resource::kFeeInvalidData, ex.what());
        return std::nullopt;
    }
}

void
PeerImp::queueValidation(
    std::shared_ptr<STValidation> const& val,
    bool isTrusted,
    UInt256 const& key,
    std::shared_ptr<protocol::TMValidation> const& packet)
{
    // An untrusted validation is counted here. When the operator drops
    // untrusted validations, it stops here, before its signature is checked.
    if (!isTrusted)
    {
        overlay_.reportInboundTraffic(
            TrafficCount::Category::ValidationUntrusted, Message::messageSize(*packet));

        if (app_.config().relayUntrustedValidations == -1)
            return;
    }

    if (!isTrusted && (tracking_.load() == Tracking::Diverged))
    {
        JLOG(pJournal_.debug()) << "Dropping untrusted validation from diverged peer";
    }
    else if (isTrusted || !app_.getFeeTrack().isLoadedLocal())
    {
        std::string const name = isTrusted ? "ChkTrust" : "ChkUntrust";

        std::weak_ptr<PeerImp> const weak = shared_from_this();
        app_.getJobQueue().addJob(
            isTrusted ? JtValidationT : JtValidationUt, name, [weak, val, packet, key] {
                if (auto const peer = weak.lock())
                    peer->checkValidation(val, key, packet);
            });
    }
    else
    {
        JLOG(pJournal_.debug()) << "Dropping untrusted validation for load";
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMGetObjectByHash> const& m)
{
    protocol::TMGetObjectByHash const& packet = *m;

    JLOG(pJournal_.trace()) << "received TMGetObjectByHash " << packet.type() << " "
                            << packet.objects_size();

    if (packet.query())
    {
        // this is a query. One asking for too many objects is charged whatever its type.
        if (rejectOversized(packet, tuning::kHardMaxReplyNodes))
            return;

        if (isSendQueueBusy())
        {
            JLOG(pJournal_.debug()) << "GetObject: Large send queue";
            return;
        }

        if (packet.type() == protocol::TMGetObjectByHash::otFETCH_PACK)
        {
            doFetchPack(m);
            return;
        }

        if (packet.type() == protocol::TMGetObjectByHash::otTRANSACTIONS)
        {
            if (!txReduceRelayEnabled())
            {
                JLOG(pJournal_.error()) << "TMGetObjectByHash: tx reduce-relay is disabled";
                fee_.update(resource::kFeeMalformedRequest, "disabled");
                return;
            }

            std::weak_ptr<PeerImp> const weak = shared_from_this();
            bool const queued = app_.getJobQueue().addJob(JtRequestedTxn, "DoTxs", [weak, m] {
                if (auto const peer = weak.lock())
                    peer->doTransactions(m);
            });
            if (!queued)
            {
                JLOG(pJournal_.warn()) << "DoTxs: job queue refused request from peer " << id_;
                return;
            }
            // Charged on admission, like an object request.
            fee_.update(resource::kFeeModerateBurdenPeer, "received a transactions request");
            return;
        }

        if (packet.has_ledgerhash())
        {
            if (!parseHash(packet.ledgerhash()))
            {
                JLOG(pJournal_.debug()) << "GetObj: malformed ledgerhash from peer " << id_;
                fee_.update(resource::kFeeMalformedRequest, "get object ledger hash");
                return;
            }
        }
        // Dispatch heavy synchronous NodeStore lookups off the peer's
        // I/O strand and onto the bounded job queue, mirroring the pattern
        // used by processLedgerRequest.
        std::weak_ptr<PeerImp> const weak = shared_from_this();
        bool const queued = app_.getJobQueue().addJob(JtLedgerReq, "RcvGetObjByHash", [weak, m] {
            auto const peer = weak.lock();
            if (!peer)
                return;
            try
            {
                peer->processGetObjectByHash(m);
            }
            catch (std::exception const& e)
            {
                // Surface backend failures (NodeStore I/O, allocation)
                // back through the resource model so a misbehaving peer
                // is still accountable rather than silently dropped.
                JLOG(peer->pJournal_.warn()) << "GetObj: handler threw: " << e.what();
                peer->charge(resource::kFeeRequestNoReply, "get object handler exception");
            }
        });
        if (!queued)
        {
            // The JobQueue is no longer accepting new work (typically
            // because it is shutting down / has been joined).
            JLOG(pJournal_.warn()) << "GetObj: job queue refused request from peer " << id_;
            return;
        }

        // Admission-time charge: a peer that floods enqueues would
        // otherwise be billed only the trivial onMessageEnd fee per
        // message until the JobQueue catches up, re-creating an
        // uncharged DoS window. Charge the base burden up-front (after
        // a successful enqueue); the per-lookup differential is added
        // in the worker.
        fee_.update(resource::kFeeModerateBurdenPeer, "received a get object by hash request");
    }
    else if (packet.type() == protocol::TMGetObjectByHash::otFETCH_PACK)
    {
        onFetchPackReply(packet);
    }
    else
    {
        onObjectReply(packet);
    }
}

bool
PeerImp::rejectOversized(protocol::TMGetObjectByHash const& message, std::size_t const limit)
{
    auto const objects{static_cast<std::size_t>(message.objects_size())};
    if (objects <= limit)
        return false;

    JLOG(pJournal_.debug()) << "GetObj: oversized " << (message.query() ? "request" : "reply")
                            << " from peer " << id_ << " (" << objects << " > " << limit << ")";
    fee_.raiseTo(
        computeOversizedGetObjectByHashFee(message.query(), limit),
        message.query() ? "oversized get object request" : "oversized get object reply");
    return true;
}

void
PeerImp::onFetchPackReply(protocol::TMGetObjectByHash const& pack)
{
    auto const bytes{inboundBytes(pack)};

    if (rejectOversized(pack, LedgerMaster::kFetchPackMaxObjects))
    {
        chargeUnusedBytes(bytes, "oversized fetch pack");
        return;
    }

    using Answer = PeerRequests<ObjectRequest>::Answer;
    auto answer{Answer::Unrequested};
    if (auto const packHash{parseHash(pack.ledgerhash())})
    {
        auto const request = ObjectRequest{
            protocol::TMGetObjectByHash::otFETCH_PACK,
            *packHash,
        };
        auto const answers{takeObjectRequests(std::span{&request, 1})};
        XRPL_ASSERT(
            answers.size() == 1, "xrpl::PeerImp::onFetchPackReply : one answer for the pack");
        answer = answers.front();
    }
    bool const late{answer == Answer::Late};
    if (answer != Answer::Awaited)
        chargeUnawaited(late, pack.objects_size(), "fetch pack");
    if (answer == Answer::Unrequested)
    {
        chargeUnusedBytes(bytes, "unrequested fetch pack");
        return;
    }

    // Nothing is stored until an object names a ledger this node lacks, and nothing from a late
    // pack.
    std::uint32_t pLSeq = 0;
    bool pLDo = false;

    // The data not charged by size: each object of a size the cache takes, once a ledger is named,
    // whether it is stored, for a ledger this node holds, or in a late pack.
    std::size_t usedBytes{};

    for (auto const& obj : pack.objects())
    {
        auto const hash{parseHash(obj.hash())};
        if (!hash)
            continue;

        // The part of a pack for a ledger this node already has is not stored.
        if (obj.has_ledgerseq() && obj.ledgerseq() != pLSeq)
        {
            if (pLDo && (pLSeq != 0))
            {
                JLOG(pJournal_.debug()) << "GetObj: Full fetch pack for " << pLSeq;
            }
            pLSeq = obj.ledgerseq();
            pLDo = !late && !app_.getLedgerMaster().haveLedger(pLSeq);

            if (!pLDo && !late)
            {
                JLOG(pJournal_.debug()) << "GetObj: fetch pack for held ledger " << pLSeq;
            }
        }

        // An object while no ledger is named is not used. One too large to cache is not stored,
        // and is charged by its size even for a ledger this node holds.
        if (pLSeq == 0 || obj.data().size() > LedgerMaster::kFetchPackMaxNodeBytes)
            continue;

        if (pLDo)
            app_.getLedgerMaster().addFetchPack(*hash, makeSlice(obj.data()));
        usedBytes += obj.data().size();
    }

    if (pLDo && (pLSeq != 0))
    {
        JLOG(pJournal_.debug()) << "GetObj: Partial fetch pack for " << pLSeq;
    }

    // makeFetchPack names a ledger on every object, so a pack naming none is useless. One whose
    // ledgers this node got meanwhile is not charged.
    if (pLSeq == 0)
        fee_.raiseTo(resource::kFeeUselessData, "get object fetch pack without ledger");
    chargeUnusedBytes(bytes - std::min(usedBytes, bytes), "unused fetch pack data");
    if (!late)
        app_.getLedgerMaster().gotFetchPack();
}

void
PeerImp::onObjectReply(protocol::TMGetObjectByHash const& reply)
{
    auto const bytes{inboundBytes(reply)};

    // A reply holds at most the few objects this node's query asked for, which bounds the arrays
    // below.
    static constexpr auto kMaxObjects{static_cast<std::size_t>(tuning::kFreeObjectsPerRequest)};
    if (rejectOversized(reply, kMaxObjects))
    {
        chargeUnusedBytes(bytes, "oversized get object reply");
        return;
    }

    // The objects with a usable hash, each with its data. An object without one is dropped. One
    // too large to cache is dropped without taking its request, which stays awaited.
    auto requestArray = std::array<ObjectRequest, kMaxObjects>{};
    auto data = std::array<Slice, kMaxObjects>{};
    std::size_t usable{};
    std::int32_t withoutHash{};
    for (auto const& obj : reply.objects())
    {
        auto const hash{parseHash(obj.hash())};
        if (!hash)
        {
            ++withoutHash;
        }
        else if (obj.data().size() <= LedgerMaster::kFetchPackMaxNodeBytes)
        {
            requestArray[usable] = ObjectRequest{reply.type(), *hash};
            data[usable] = makeSlice(obj.data());
            ++usable;
        }
    }
    auto const requests{std::span{requestArray}.first(usable)};

    // No usable object, so no request is taken: a reply holding none (as from a peer that has none
    // of the objects asked of it) or only objects too large to cache is charged by its size, and
    // its objects without a usable hash as unrequested.
    if (requests.empty())
    {
        chargeUnusedBytes(bytes, "get object reply with no usable object");
        if (withoutHash > 0)
            chargeUnrequested(withoutHash, "get object reply objects without a usable hash");
        return;
    }

    using Answer = PeerRequests<ObjectRequest>::Answer;
    auto const answers{takeObjectRequests(requests)};
    XRPL_ASSERT(
        answers.size() == requests.size(), "xrpl::PeerImp::onObjectReply : one answer per request");
    bool const late{std::ranges::contains(answers, Answer::Late)};

    // The objects that answer no request. An object too large to cache is charged by its size
    // alone, as its request stays awaited.
    auto const unrequested{
        withoutHash + static_cast<std::int32_t>(std::ranges::count(answers, Answer::Unrequested)),
    };

    // Store each object whose request was awaited, and drop the rest, which includes a later copy
    // of an object already stored. The reply is charged by its size less the data that answers a
    // request, awaited or late.
    std::size_t usedBytes{};
    for (std::size_t i{}; i < requests.size(); ++i)
    {
        if (answers[i] == Answer::Awaited)
            app_.getLedgerMaster().addFetchPack(requests[i].second, data[i]);
        if (answers[i] != Answer::Unrequested)
            usedBytes += data[i].size();
    }
    chargeUnusedBytes(bytes - std::min(usedBytes, bytes), "unused get object reply data");

    // Charged as late if any object answered a request that had expired, otherwise for the objects
    // that answer none.
    if (late || unrequested > 0)
        chargeUnawaited(late, unrequested, "get object reply");
}

void
PeerImp::chargeUnawaited(bool const late, std::int32_t const entries, std::string const& what)
{
    if (late)
    {
        JLOG(pJournal_.debug()) << "Late " << what << " from peer " << id_;
        fee_.raiseTo(resource::kFeeUselessData, "late " + what);
        return;
    }
    chargeUnrequested(entries, "unrequested " + what);
}

std::size_t
PeerImp::inboundBytes(::google::protobuf::Message const& m) const
{
    // A message handled without onMessageBegin, as in tests, is measured by its parsed size.
    return inboundMessageBytes_ != 0 ? inboundMessageBytes_ : Message::totalSize(m);
}

void
PeerImp::chargeUnusedBytes(std::size_t const bytes, std::string_view const reason)
{
    auto const fee{computeReplyBytesFee(bytes)};
    if (fee.cost() == 0)
        return;

    JLOG(pJournal_.debug()) << reason << ": " << bytes << " bytes from peer " << id_;
    fee_.raiseTo(fee, std::string{reason});
}

void
PeerImp::chargeUnawaitedLedgerData(
    bool const late,
    std::size_t const bytes,
    std::string const& what)
{
    auto const reason{(late ? "late " : "unrequested ") + what};
    JLOG(pJournal_.debug()) << reason << " from peer " << id_;
    fee_.raiseTo(resource::kFeeUselessData, reason);
    if (!late)
        fee_.raiseTo(computeReplyBytesFee(bytes), reason);
}

template <class Handler>
void
PeerImp::addCountedJob(
    std::atomic<std::int32_t> PeerImp::* jobs,
    JobType type,
    std::string const& name,
    Handler&& handler)
{
    ++(this->*jobs);
    if (!app_.getJobQueue().addJob(
            type,
            name,
            [jobs,
             weak = std::weak_ptr<PeerImp>{shared_from_this()},
             handler = std::forward<Handler>(handler)] {
                auto const that = weak.lock();
                if (!that)
                    return;
                ScopeExit const done{[&count = (*that).*jobs] { --count; }};
                handler(that);
            }))
    {
        --(this->*jobs);
    }
}

void
PeerImp::processGetObjectByHash(std::shared_ptr<protocol::TMGetObjectByHash> const& m)
{
    // Checked again here, since the queue may have filled while this job waited.
    if (isSendQueueBusy())
    {
        JLOG(pJournal_.debug()) << "processGetObjectByHash: Large send queue";
        return;
    }

    protocol::TMGetObjectByHash const& packet = *m;

    protocol::TMGetObjectByHash reply;
    reply.set_query(false);
    reply.set_type(packet.type());

    if (packet.has_ledgerhash())
    {
        reply.set_ledgerhash(packet.ledgerhash());
    }

    // Defense in depth: caller (onMessage) already validates cheap
    // structural properties of the request before dispatching here:
    //   - objects_size() <= kHardMaxReplyNodes (oversize gate)
    //   - if has_ledgerhash() then ledgerhash is UInt256-sized
    // The iteration cap below mirrors the oversize gate so this method
    // remains safe if invoked directly by tests or future callers, and
    // a peer cannot drive unbounded NodeStore lookups by sending
    // non-existent hashes.
    auto const requested = packet.objects_size();
    auto const iterLimit = std::min(requested, tuning::kHardMaxReplyNodes);
    auto const entries = packet.objects() | std::views::take(iterLimit);

    // Every hash is checked before any lookup, so a malformed one cannot end the request after the
    // lookups and before they are charged.
    if (!std::ranges::all_of(
            entries, [](auto const& obj) { return parseHash(obj.hash()).has_value(); }))
    {
        charge(resource::kFeeMalformedRequest, "TMGetObjectByHash: object hash size");
        return;
    }

    // A hash listed more than once is served once.
    auto repeats = RepeatFilter<UInt256>{static_cast<std::size_t>(iterLimit)};
    auto budget = Budget{tuning::kSoftMaxReplyBytes};

    for (auto const& obj : entries)
    {
        if (budget.isExhausted())
            break;

        UInt256 const hash = UInt256::fromRaw(obj.hash());
        if (!repeats.insert(hash))
            continue;
        // VFALCO TODO Move this someplace more sensible so we don't
        //             need to inject the NodeStore interfaces.
        std::uint32_t const seq{obj.has_ledgerseq() ? obj.ledgerseq() : 0};
        auto const nodeObject = app_.getNodeStore().fetchNodeObject(hash, seq);
        if (!nodeObject)
            continue;

        protocol::TMIndexedObject& newObj = *reply.add_objects();
        newObj.set_hash(hash.begin(), hash.size());
        auto const& data = nodeObject->getData();
        newObj.set_data(data.data(), data.size());
        budget.spend(data.size());
        if (obj.has_ledgerseq())
            newObj.set_ledgerseq(obj.ledgerseq());
    }

    if (repeats.hasRepeats())
        charge(resource::kFeeUselessData, "TMGetObjectByHash: repeated hashes");

    // Apply work-proportional charge. `charge()` posts the disconnect
    // step (if any) back to strand_, so it is safe to call from this
    // JobQueue worker thread.
    charge(
        // Charged by the request's size, not the lookups done, to discourage large requests. A
        // repeated hash, or one left out once the reply is full, is billed as a miss.
        computeGetObjectByHashFee(requested, reply.objects_size()),
        "processed get object by hash request");

    JLOG(pJournal_.trace()) << "GetObj: " << reply.objects_size() << " of " << requested << ", "
                            << budget.spent() << " bytes";

    // The per-object charge does not see how large the objects are, so the reply is also charged
    // by its size.
    sendChargedReply(
        std::make_shared<Message>(reply, protocol::mtGET_OBJECTS), "TMGetObjectByHash: reply size");
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMHaveTransactions> const& m)
{
    if (!txReduceRelayEnabled())
    {
        JLOG(pJournal_.error()) << "TMHaveTransactions: tx reduce-relay is disabled";
        fee_.update(resource::kFeeMalformedRequest, "disabled");
        return;
    }

    std::weak_ptr<PeerImp> const weak = shared_from_this();
    app_.getJobQueue().addJob(JtMissingTxn, "HandleHaveTxs", [weak, m] {
        if (auto const peer = weak.lock())
            peer->handleHaveTransactions(m);
    });
}

void
PeerImp::handleHaveTransactions(std::shared_ptr<protocol::TMHaveTransactions> const& m)
{
    protocol::TMGetObjectByHash tmBH;
    tmBH.set_type(protocol::TMGetObjectByHash_ObjectType_otTRANSACTIONS);
    tmBH.set_query(true);

    JLOG(pJournal_.trace()) << "received TMHaveTransactions " << m->hashes_size();

    // A hash listed more than once is requested once, since the peer serves a repeated hash once
    // and charges for the repeat.
    auto repeats = RepeatFilter<UInt256>{
        std::min(static_cast<std::size_t>(m->hashes_size()), reduce_relay::kMaxTxQueueSize)};

    for (auto const& rawHash : m->hashes())
    {
        auto const parsedHash{parseHash(rawHash)};
        if (!parsedHash)
        {
            JLOG(pJournal_.debug()) << "TMHaveTransactions with invalid hash size";
            charge(resource::kFeeMalformedRequest, "TMHaveTransactions: hash size");
            return;
        }

        UInt256 const hash = *parsedHash;
        if (!repeats.insert(hash))
            continue;

        auto const txn = app_.getMasterTransaction().fetchFromCache(hash);

        JLOG(pJournal_.trace()) << "checking transaction " << (bool)txn;

        if (!txn)
        {
            JLOG(pJournal_.debug()) << "adding transaction to request";

            auto obj = tmBH.add_objects();
            obj->set_hash(hash.data(), hash.size());
        }
        else
        {
            // Erase only if a peer has seen this tx. If the peer has not
            // seen this tx then the tx could not has been queued for this
            // peer.
            removeTxQueue(hash);
        }
    }

    JLOG(pJournal_.trace()) << "transaction request object is " << tmBH.objects_size();

    if (tmBH.objects_size() > 0)
        send(std::make_shared<Message>(tmBH, protocol::mtGET_OBJECTS));
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMTransactions> const& m)
{
    if (!txReduceRelayEnabled())
    {
        JLOG(pJournal_.error()) << "TMTransactions: tx reduce-relay is disabled";
        fee_.update(resource::kFeeMalformedRequest, "disabled");
        return;
    }

    // Also dropped before parsing (see MessageLimits); this is a backstop.
    if (m->transactions_size() > reduce_relay::kMaxTxQueueSize)
    {
        JLOG(pJournal_.error()) << "TMTransactions: transaction list too large";
        fee_.update(resource::kFeeMalformedRequest, "Transaction list too large");
        return;
    }

    JLOG(pJournal_.trace()) << "received TMTransactions " << m->transactions_size();

    overlay_.addTxMetrics(m->transactions_size());

    for (std::uint32_t i = 0; i < m->transactions_size(); ++i)
    {
        handleTransaction(
            std::shared_ptr<protocol::TMTransaction>(
                m->mutable_transactions(i), [](protocol::TMTransaction*) {}),
            false,
            true);
    }
}

void
PeerImp::onMessage(std::shared_ptr<protocol::TMSquelch> const& m)
{
    dispatch(strand_, [self = shared_from_this(), m] {
        if (!m->has_validatorpubkey())
        {
            self->fee_.update(resource::kFeeInvalidData, "squelch no pubkey");
            return;
        }
        auto const validator = m->validatorpubkey();
        auto const slice{makeSlice(validator)};
        if (!detail::squelchValidatorKeyValid(
                slice, self->app_.getLedgerMaster().getValidatedRules()))
        {
            self->fee_.update(resource::kFeeInvalidData, "squelch bad pubkey");
            return;
        }
        PublicKey const key(slice);

        // Ignore the squelch for validator's own messages.
        if (key == self->app_.getValidationPublicKey())
        {
            JLOG(self->pJournal_.debug())
                << "onMessage: TMSquelch discarding validator's squelch " << slice;
            return;
        }

        std::chrono::seconds const duration{m->has_squelchduration() ? m->squelchduration() : 0};
        if (!m->squelch())
        {
            self->squelch_.removeSquelch(key);
        }
        else if (
            self->squelch_.addSquelch(key, duration) ==
            reduce_relay::AddSquelchResult::InvalidDuration)
        {
            self->fee_.update(resource::kFeeInvalidData, "squelch duration");
        }

        JLOG(self->pJournal_.debug())
            << "onMessage: TMSquelch " << slice << " " << self->id() << " " << duration.count();
    });
}

//--------------------------------------------------------------------------

void
PeerImp::addLedger(UInt256 const& hash, std::scoped_lock<std::mutex> const& lockedRecentLock)
{
    // lockedRecentLock is passed as a reminder that recentLock_ must be
    // locked by the caller.
    (void)lockedRecentLock;

    if (std::ranges::find(recentLedgers_, hash) != recentLedgers_.end())
        return;

    recentLedgers_.push_back(hash);
}

void
PeerImp::doFetchPack(std::shared_ptr<protocol::TMGetObjectByHash> const& packet)
{
    // VFALCO TODO Invert this dependency using an observer and shared state
    // object. Don't queue fetch pack jobs if we're under load or we already
    // have some queued.
    if (app_.getFeeTrack().isLoadedLocal() ||
        (app_.getLedgerMaster().getValidatedLedgerAge() > 40s) ||
        (app_.getJobQueue().getJobCount(JtPack) > 10))
    {
        JLOG(pJournal_.info()) << "Too busy to make fetch pack";
        return;
    }

    auto const parsedHash{parseHash(packet->ledgerhash())};
    if (!parsedHash)
    {
        JLOG(pJournal_.warn()) << "FetchPack hash size malformed";
        fee_.update(resource::kFeeMalformedRequest, "hash size");
        return;
    }

    fee_.fee = resource::kFeeHeavyBurdenPeer;

    UInt256 const hash = *parsedHash;

    std::weak_ptr<PeerImp> const weak = shared_from_this();
    auto const elapsed = UptimeClock::now();
    auto const pap = &app_;
    app_.getJobQueue().addJob(JtPack, "MakeFetchPack", [pap, weak, packet, hash, elapsed] {
        // Checked again here, since the queue may have filled while this job waited.
        auto const peer = weak.lock();
        if (!peer)
            return;
        if (peer->isSendQueueBusy())
        {
            JLOG(peer->pJournal_.debug()) << "MakeFetchPack: Large send queue";
            return;
        }
        pap->getLedgerMaster().makeFetchPack(weak, packet, hash, elapsed);
    });
}

void
PeerImp::doTransactions(std::shared_ptr<protocol::TMGetObjectByHash> const& packet)
{
    protocol::TMTransactions reply;

    JLOG(pJournal_.trace()) << "received TMGetObjectByHash requesting tx "
                            << packet->objects_size();

    if (packet->objects_size() > reduce_relay::kMaxTxQueueSize)
    {
        JLOG(pJournal_.debug()) << "doTransactions, invalid number of hashes";
        charge(resource::kFeeMalformedRequest, "TMGetObjectByHash: too many transactions");
        return;
    }

    // Checked again here, since the queue may have filled while this job waited.
    if (isSendQueueBusy())
    {
        JLOG(pJournal_.debug()) << "doTransactions: Large send queue";
        return;
    }

    // Every hash is checked before any lookup, as for an object request.
    if (!std::ranges::all_of(
            packet->objects(), [](auto const& obj) { return parseHash(obj.hash()).has_value(); }))
    {
        charge(resource::kFeeMalformedRequest, "TMGetObjectByHash: transaction hash size");
        return;
    }

    // A hash listed more than once is served once.
    auto repeats = RepeatFilter<UInt256>{static_cast<std::size_t>(packet->objects_size())};
    auto budget = Budget{tuning::kSoftMaxReplyBytes};

    for (auto const& obj : packet->objects())
    {
        if (budget.isExhausted())
            break;

        auto const hash{UInt256::fromRaw(obj.hash())};
        if (!repeats.insert(hash))
            continue;

        auto const txn = app_.getMasterTransaction().fetchFromCache(hash);

        if (!txn)
        {
            JLOG(pJournal_.debug()) << "doTransactions, transaction not found " << hash;
            charge(resource::kFeeMalformedRequest, "TMGetObjectByHash: transaction not found");
            // The transactions already serialized are charged as a reply of their size would be.
            if (auto const fee{computeReplyBytesFee(budget.spent())}; fee.cost() > 0)
                charge(fee, "TMGetObjectByHash: transactions reply size");
            return;
        }

        Serializer s;
        auto tx = reply.add_transactions();
        auto const sttx = txn->getSTransaction();
        sttx->add(s);
        tx->set_rawtransaction(s.data(), s.size());
        budget.spend(s.size());
        tx->set_status(
            txn->getStatus() == TransStatus::INCLUDED ? protocol::tsCURRENT : protocol::tsNEW);
        tx->set_deferred(txn->getSubmitResult().queued);
    }

    if (repeats.hasRepeats())
        charge(resource::kFeeUselessData, "TMGetObjectByHash: repeated transaction hashes");

    if (reply.transactions_size() == 0)
        return;

    // Free up to tuning::kFreeReplyBytes, then charged by size.
    sendChargedReply(
        std::make_shared<Message>(reply, protocol::mtTRANSACTIONS),
        "TMGetObjectByHash: transactions reply size");
}

void
PeerImp::checkTransaction(
    HashRouterFlags flags,
    bool checkSignature,
    std::shared_ptr<STTx const> const& stx,
    bool batch)
{
    // VFALCO TODO Rewrite to not use exceptions
    try
    {
        // charge strongly for relaying batch txns
        // LCOV_EXCL_START
        /*
           There is no need to check whether the featureBatchV1_1 amendment is
           enabled.

           * If the `tfInnerBatchTxn` flag is set, and the amendment is
           enabled, then it's an invalid transaction because inner batch
           transactions should not be relayed.
           * If the `tfInnerBatchTxn` flag is set, and the amendment is *not*
           enabled, then the transaction is malformed because it's using an
           "unknown" flag. There's no need to waste the resources to send it
           to the transaction engine.

           We don't normally check transaction validity at this level, but
           since we _need_ to check it when the amendment is enabled, we may as
           well drop it if the flag is set regardless.
        */
        if (stx->isFlag(tfInnerBatchTxn))
        {
            JLOG(pJournal_.warn()) << "Ignoring Network relayed Tx containing "
                                      "tfInnerBatchTxn (checkSignature).";
            charge(resource::kFeeModerateBurdenPeer, "inner batch txn");
            return;
        }
        // LCOV_EXCL_STOP

        // Expired?
        if (stx->isFieldPresent(sfLastLedgerSequence) &&
            (stx->getFieldU32(sfLastLedgerSequence) < app_.getLedgerMaster().getValidLedgerIndex()))
        {
            JLOG(pJournal_.info()) << "Marking transaction " << stx->getTransactionID()
                                   << "as BAD because it's expired";
            app_.getHashRouter().setFlags(stx->getTransactionID(), HashRouterFlags::BAD);
            charge(resource::kFeeUselessData, "expired tx");
            return;
        }

        if (isPseudoTx(*stx))
        {
            // Don't do anything with pseudo transactions except put them in the
            // TransactionMaster cache
            std::string reason;
            auto tx = std::make_shared<Transaction>(stx, reason, app_);
            XRPL_ASSERT(
                tx->getStatus() == TransStatus::NEW,
                "xrpl::PeerImp::checkTransaction Transaction created "
                "correctly");
            if (tx->getStatus() == TransStatus::NEW)
            {
                JLOG(pJournal_.debug()) << "Processing " << (batch ? "batch" : "unsolicited")
                                        << " pseudo-transaction tx " << tx->getID();

                // Cache only: it is neither relayed nor announced to peers.
                app_.getMasterTransaction().canonicalize(&tx);
                if (!batch)
                {
                    JLOG(pJournal_.debug()) << "Charging for pseudo-transaction tx " << tx->getID();
                    charge(resource::kFeeUselessData, "pseudo tx");
                }

                return;
            }
        }

        // The ingress fee check and checkValidity use the same rules, so they
        // agree on whether OnChainManifests is enabled.
        auto const& validatedRules = app_.getLedgerMaster().getValidatedRules();

        // A manifest-authorized SetManifest's Fee follows the voted base fee,
        // so a miss may be a fee setting this server has not reached yet.
        // Drop it before any manifest signature work, but do not mark it bad:
        // the same bytes can become canonical here.
        if (auto const [fee, feeReason] = checkManifestIngressFee(app_, *stx, validatedRules);
            fee == ManifestIngressFee::Refused)
        {
            JLOG(pJournal_.trace()) << "Dropping manifest-authorized tx " << stx->getTransactionID()
                                    << ": " << feeReason;
            charge(resource::kFeeUselessData, "manifest fee miss");
            return;
        }

        if (checkSignature)
        {
            // Check the signature before handing off to the job queue.
            if (auto [valid, validReason] = checkValidity(
                    app_.getHashRouter(),
                    *stx,
                    validatedRules,
                    app_.getNetworkIDService().getNetworkID(),
                    app_.getLedgerMaster().getValidatedLedger());
                valid != Validity::Valid)
            {
                if (!validReason.empty())
                {
                    JLOG(pJournal_.debug()) << "Exception checking transaction: " << validReason;
                }

                // A canonical SetManifest envelope relayed before
                // OnChainManifests is enabled on this node, or before
                // QuantumUOV when its manifest holds a uov key form, can
                // verify once the amendment is. Do not mark it bad, and do not charge the peer,
                // which may already run with the amendment. Any other SetManifest is handled as an
                // invalid signature below.
                if (isSetManifestBeforeActivation(
                        *stx, validatedRules, app_.getNetworkIDService().getNetworkID()))
                {
                    return;
                }

                // Cache BAD only for a verdict that cannot flip under later rules: not
                // for a role-signature transaction before fixCleanup3_4_0, and not
                // for one that signs with a UOV reference before QuantumUOV. Until
                // then checkValidity's own era-scoped cache handles repeat lookups.
                if (sigBadIsFinal(*stx, validatedRules))
                {
                    app_.getHashRouter().setFlags(stx->getTransactionID(), HashRouterFlags::BAD);
                }
                charge(resource::kFeeInvalidSignature, "check transaction signature failure");
                return;
            }
        }
        else
        {
            forceValidity(app_.getHashRouter(), stx->getTransactionID(), Validity::Valid);
        }

        std::string reason;
        auto tx = std::make_shared<Transaction>(stx, reason, app_);

        if (tx->getStatus() == TransStatus::INVALID)
        {
            if (!reason.empty())
            {
                JLOG(pJournal_.debug()) << "Exception checking transaction: " << reason;
            }
            app_.getHashRouter().setFlags(stx->getTransactionID(), HashRouterFlags::BAD);
            charge(resource::kFeeInvalidSignature, "tx (impossible)");
            return;
        }

        bool const trusted = any(flags & HashRouterFlags::TRUSTED);
        app_.getOPs().processTransaction(tx, trusted, false, NetworkOPs::FailHard::No);
    }
    catch (std::exception const& ex)
    {
        JLOG(pJournal_.warn()) << "Exception in " << __func__ << ": " << ex.what();
        app_.getHashRouter().setFlags(stx->getTransactionID(), HashRouterFlags::BAD);
        using namespace std::string_literals;
        charge(resource::kFeeInvalidData, "tx "s + ex.what());
    }
}

// Called from our JobQueue
void
PeerImp::checkPropose(
    bool isTrusted,
    std::shared_ptr<protocol::TMProposeSet> const& packet,
    RCLCxPeerPos peerPos)
{
    JLOG(pJournal_.trace()) << "Checking " << (isTrusted ? "trusted" : "UNTRUSTED") << " proposal";

    XRPL_ASSERT(packet, "xrpl::PeerImp::checkPropose : non-null packet");

    // A cluster peer is known by its secp256k1 node key, which stands in for no uov signature:
    // a proposal by a uov validator reference is checked whatever the peer.
    if ((!cluster() || pq::isValidatorReference(peerPos.publicKey().slice())) &&
        !peerPos.checkSign())
    {
        std::string const desc{"Proposal fails sig check"};
        JLOG(pJournal_.warn()) << desc;
        charge(resource::kFeeInvalidSignature, desc);
        return;
    }

    bool relay = false;

    if (isTrusted)
    {
        relay = app_.getOPs().processTrustedProposal(peerPos);
    }
    else
    {
        relay = app_.config().relayUntrustedProposals == 1 || cluster();
    }

    if (relay)
    {
        // haveMessage contains peers, which are suppressed; i.e. the peers
        // are the source of the message, consequently the message should
        // not be relayed to these peers. But the message must be counted
        // as part of the squelch logic.
        auto haveMessage =
            app_.getOverlay().relay(*packet, peerPos.suppressionID(), peerPos.publicKey());
        if (!haveMessage.empty())
        {
            overlay_.updateSlotAndSquelch(
                peerPos.suppressionID(),
                peerPos.publicKey(),
                std::move(haveMessage),
                protocol::mtPROPOSE_LEDGER);
        }
    }
}

void
PeerImp::checkValidation(
    std::shared_ptr<STValidation> const& val,
    UInt256 const& key,
    std::shared_ptr<protocol::TMValidation> const& packet)
{
    if (!val->isValid())
    {
        std::string const desc{"Validation forwarded by peer is invalid"};
        JLOG(pJournal_.debug()) << desc;

        // The signature depends only on the bytes. So copies are charged as
        // invalid, like copies of bytes that do not parse. isValid() also
        // returns false when the check itself throws (e.g. bad_alloc). Such
        // bytes are flagged too: that needs the node to be failing anyway.
        app_.getHashRouter().setFlags(key, HashRouterFlags::BAD);
        charge(resource::kFeeInvalidSignature, desc);
        return;
    }

    // FIXME it should be safe to remove this try/catch. Investigate codepaths.
    try
    {
        if (app_.getOPs().recvValidation(val, std::to_string(id())) || cluster())
        {
            // haveMessage contains peers, which are suppressed; i.e. the peers
            // are the source of the message, consequently the message should
            // not be relayed to these peers. But the message must be counted
            // as part of the squelch logic.
            auto haveMessage =
                overlay_.relay(*packet, key, val->getSignerPublic(), val->isTrusted());
            if (!haveMessage.empty())
            {
                overlay_.updateSlotAndSquelch(
                    key, val->getSignerPublic(), std::move(haveMessage), protocol::mtVALIDATION);
            }
        }
    }
    catch (std::exception const& ex)
    {
        JLOG(pJournal_.trace()) << "Exception processing validation: " << ex.what();
        using namespace std::string_literals;
        charge(resource::kFeeMalformedRequest, "validation "s + ex.what());
    }
}

// Returns the best peer that can help us get the TX tree `rootHash`, and has room to relay a
// request from `requester`.
//
static std::shared_ptr<PeerImp>
getPeerWithTree(
    OverlayImpl const& ov,
    UInt256 const& rootHash,
    Peer::ID requester,
    PeerImp const* skip)
{
    std::shared_ptr<PeerImp> ret;
    int retScore = 0;

    ov.forEach([&](std::shared_ptr<PeerImp>&& p) {
        if (p->hasTxSet(rootHash) && p.get() != skip && p->hasRelayedRequestRoom(requester))
        {
            auto const score = p->getScore(true);
            if (!ret || (score > retScore))
            {
                ret = std::move(p);
                retScore = score;
            }
        }
    });

    return ret;
}

// Returns a random peer weighted by how likely to have the ledger `ledgerHash` and how responsive
// it is, among those with room to relay a request from `requester`.
//
static std::shared_ptr<PeerImp>
getPeerWithLedger(
    OverlayImpl const& ov,
    UInt256 const& ledgerHash,
    Peer::ID requester,
    LedgerIndex ledger,
    PeerImp const* skip)
{
    std::shared_ptr<PeerImp> ret;
    int retScore = 0;

    ov.forEach([&](std::shared_ptr<PeerImp>&& p) {
        if (p->hasLedger(ledgerHash, ledger) && p.get() != skip &&
            p->hasRelayedRequestRoom(requester))
        {
            auto const score = p->getScore(true);
            if (!ret || (score > retScore))
            {
                ret = std::move(p);
                retScore = score;
            }
        }
    });

    return ret;
}

void
PeerImp::sendLedgerBase(
    std::shared_ptr<Ledger const> const& ledger,
    protocol::TMLedgerData& ledgerData)
{
    JLOG(pJournal_.trace()) << "sendLedgerBase: Base data";

    Serializer s(sizeof(LedgerHeader));
    addRaw(ledger->header(), s);
    ledgerData.add_nodes()->set_nodedata(s.getDataPtr(), s.getLength());

    auto const& stateMap{ledger->stateMap()};
    if (stateMap.getHash() != beast::kZero)
    {
        // Return account state root node if possible
        Serializer root(768);

        stateMap.serializeRoot(root);
        ledgerData.add_nodes()->set_nodedata(root.getDataPtr(), root.getLength());

        if (ledger->header().txHash != beast::kZero)
        {
            auto const& txMap{ledger->txMap()};
            if (txMap.getHash() != beast::kZero)
            {
                // Return TX root node if possible
                root.erase();
                txMap.serializeRoot(root);
                ledgerData.add_nodes()->set_nodedata(root.getDataPtr(), root.getLength());
            }
        }
    }

    auto const message{std::make_shared<Message>(ledgerData, protocol::mtLEDGER_DATA)};
    send(message);
}

std::shared_ptr<Ledger const>
PeerImp::getLedger(std::shared_ptr<protocol::TMGetLedger> const& m)
{
    JLOG(pJournal_.trace()) << "getLedger: Ledger";

    std::shared_ptr<Ledger const> ledger;

    if (m->has_ledgerhash())
    {
        // Attempt to find ledger by hash
        UInt256 const ledgerHash = UInt256::fromRaw(m->ledgerhash());
        ledger = app_.getLedgerMaster().getLedgerByHash(ledgerHash);
        if (!ledger)
        {
            JLOG(pJournal_.trace()) << "getLedger: Don't have ledger with hash " << ledgerHash;

            if (m->has_querytype() && !m->has_requestcookie())
            {
                // Attempt to relay the request to a peer
                auto const request = RelayedRequest{id(), ledgerHash, m->itype()};
                if (auto const peer = getPeerWithLedger(
                        overlay_, ledgerHash, id(), m->has_ledgerseq() ? m->ledgerseq() : 0, this);
                    peer &&
                    peer->addRelayedRequest(
                        request,
                        computeRelayedRequestFee(static_cast<std::size_t>(m->nodeids_size()))))
                {
                    m->set_requestcookie(id());
                    peer->send(std::make_shared<Message>(*m, protocol::mtGET_LEDGER));
                    JLOG(pJournal_.debug()) << "getLedger: Request relayed to peer";
                    return ledger;
                }

                JLOG(pJournal_.trace()) << "getLedger: No peer to relay request to has room for it";
            }
        }
    }
    else if (m->has_ledgerseq())
    {
        // Attempt to find ledger by sequence
        if (m->ledgerseq() < app_.getLedgerMaster().getEarliestFetch())
        {
            JLOG(pJournal_.debug()) << "getLedger: Early ledger sequence request";
        }
        else
        {
            ledger = app_.getLedgerMaster().getLedgerBySeq(m->ledgerseq());
            if (!ledger)
            {
                JLOG(pJournal_.debug())
                    << "getLedger: Don't have ledger with sequence " << m->ledgerseq();
            }
        }
    }
    else if (m->has_ltype() && m->ltype() == protocol::ltCLOSED)
    {
        ledger = app_.getLedgerMaster().getClosedLedger();
    }

    if (ledger)
    {
        // Validate retrieved ledger sequence
        auto const ledgerSeq{ledger->header().seq};
        if (m->has_ledgerseq())
        {
            if (ledgerSeq != m->ledgerseq())
            {
                // Do not resource charge a peer responding to a relay
                if (!m->has_requestcookie())
                    charge(resource::kFeeMalformedRequest, "get_ledger ledgerSeq");

                ledger.reset();
                JLOG(pJournal_.warn()) << "getLedger: Invalid ledger sequence " << ledgerSeq;
            }
        }
        else if (ledgerSeq < app_.getLedgerMaster().getEarliestFetch())
        {
            ledger.reset();
            JLOG(pJournal_.debug()) << "getLedger: Early ledger sequence request " << ledgerSeq;
        }
    }
    else
    {
        JLOG(pJournal_.debug()) << "getLedger: Unable to find ledger";
    }

    return ledger;
}

std::shared_ptr<SHAMap const>
PeerImp::getTxSet(std::shared_ptr<protocol::TMGetLedger> const& m) const
{
    JLOG(pJournal_.trace()) << "getTxSet: TX set";

    UInt256 const txSetHash = UInt256::fromRaw(m->ledgerhash());
    std::shared_ptr<SHAMap> shaMap{app_.getInboundTransactions().getSet(txSetHash, false)};
    if (!shaMap)
    {
        if (m->has_querytype() && !m->has_requestcookie())
        {
            // Attempt to relay the request to a peer
            auto const request = RelayedRequest{id(), txSetHash, m->itype()};
            if (auto const peer = getPeerWithTree(overlay_, txSetHash, id(), this); peer &&
                peer->addRelayedRequest(
                    request, computeRelayedRequestFee(static_cast<std::size_t>(m->nodeids_size()))))
            {
                m->set_requestcookie(id());
                peer->send(std::make_shared<Message>(*m, protocol::mtGET_LEDGER));
                JLOG(pJournal_.debug()) << "getTxSet: Request relayed";
            }
            else
            {
                JLOG(pJournal_.debug()) << "getTxSet: No peer to relay request to has room for it";
            }
        }
        else
        {
            JLOG(pJournal_.debug()) << "getTxSet: Failed to find TX set";
        }
    }

    return shaMap;
}

void
PeerImp::processLedgerRequest(
    std::shared_ptr<protocol::TMGetLedger> const& m,
    std::vector<SHAMapNodeID> nodeIDs)
{
    std::shared_ptr<Ledger const> ledger;
    std::shared_ptr<SHAMap const> sharedMap;
    SHAMap const* map{nullptr};
    protocol::TMLedgerData ledgerData;
    bool fatLeaves{true};
    auto const itype{m->itype()};

    if (isSendQueueBusyFor(*this, itype))
    {
        JLOG(pJournal_.debug()) << "processLedgerRequest: Large send queue";
        return;
    }

    if (itype == protocol::liTS_CANDIDATE)
    {
        if (sharedMap = getTxSet(m); !sharedMap)
            return;
        map = sharedMap.get();

        // Fill out the reply
        ledgerData.set_ledgerseq(0);
        ledgerData.set_ledgerhash(m->ledgerhash());
        ledgerData.set_type(protocol::liTS_CANDIDATE);
        if (m->has_requestcookie())
            ledgerData.set_requestcookie(m->requestcookie());

        // We'll already have most transactions
        fatLeaves = false;
    }
    else
    {
        if (app_.getFeeTrack().isLoadedLocal() && !cluster())
        {
            JLOG(pJournal_.debug()) << "processLedgerRequest: Too busy";
            return;
        }

        if (ledger = getLedger(m); !ledger)
            return;

        // Fill out the reply
        auto const ledgerHash{ledger->header().hash};
        ledgerData.set_ledgerhash(ledgerHash.begin(), ledgerHash.size());
        ledgerData.set_ledgerseq(ledger->header().seq);
        ledgerData.set_type(itype);
        if (m->has_requestcookie())
            ledgerData.set_requestcookie(m->requestcookie());

        switch (itype)
        {
            case protocol::liBASE:
                sendLedgerBase(ledger, ledgerData);
                return;

            case protocol::liTX_NODE:
                map = &ledger->txMap();
                JLOG(pJournal_.trace())
                    << "processLedgerRequest: TX map hash " << to_string(map->getHash());
                break;

            case protocol::liAS_NODE:
                map = &ledger->stateMap();
                JLOG(pJournal_.trace())
                    << "processLedgerRequest: Account state map hash " << to_string(map->getHash());
                break;

            default:
                // This case should not be possible here
                JLOG(pJournal_.error()) << "processLedgerRequest: Invalid ledger info type";
                return;
        }
    }

    if (map == nullptr)
    {
        JLOG(pJournal_.warn()) << "processLedgerRequest: Unable to find map";
        return;
    }

    // Add requested node data to reply
    if (!nodeIDs.empty())
    {
        std::uint32_t const defaultDepth = isHighLatency() ? 2 : 1;
        auto const queryDepth{m->has_querydepth() ? m->querydepth() : defaultDepth};

        std::vector<SHAMapNodeData> data;
        data.reserve(tuning::kSoftMaxReplyNodes);
        auto const useLedgerNodeDepth = supportsFeature(ProtocolFeature::LedgerNodeDepth);

        auto budget = Budget{tuning::kSoftMaxReplyBytes};

        for (auto const& nodeID : nodeIDs)
        {
            if (ledgerData.nodes_size() >= tuning::kSoftMaxReplyNodes || budget.isExhausted())
                break;

            data.clear();

            try
            {
                if (map->getNodeFat(nodeID, data, fatLeaves, queryDepth))
                {
                    JLOG(pJournal_.trace())
                        << "processLedgerRequest: getNodeFat got " << data.size() << " nodes";

                    for (auto const& d : data)
                    {
                        if (ledgerData.nodes_size() >= tuning::kHardMaxReplyNodes ||
                            budget.isExhausted())
                            break;

                        protocol::TMLedgerNode* node{ledgerData.add_nodes()};
                        node->set_nodedata(d.data.data(), d.data.size());
                        budget.spend(d.data.size());

                        // When the LedgerNodeDepth protocol feature is not supported by the peer,
                        // we always set the `nodeid` field. However, when it is supported then we
                        // set the `id` field for inner nodes and the `depth` field for leaf nodes.
                        if (!useLedgerNodeDepth)
                        {
                            node->set_nodeid(d.nodeID.getRawString());
                        }
                        else if (d.isLeaf)
                        {
                            REACHABLE("xrpl::PeerImp : emit leaf depth in reply");
                            node->set_depth(d.nodeID.getDepth());
                        }
                        else
                        {
                            REACHABLE("xrpl::PeerImp : emit inner id in reply");
                            node->set_id(d.nodeID.getRawString());
                        }
                    }
                }
                else
                {
                    JLOG(pJournal_.warn()) << "processLedgerRequest: getNodeFat returns false";
                }
            }
            catch (std::exception const& e)
            {
                std::string info;
                switch (itype)
                {
                    case protocol::liBASE:
                        // This case should not be possible here
                        info = "Ledger base";
                        break;

                    case protocol::liTX_NODE:
                        info = "TX node";
                        break;

                    case protocol::liAS_NODE:
                        info = "AS node";
                        break;

                    case protocol::liTS_CANDIDATE:
                        info = "TS candidate";
                        break;

                    default:
                        info = "Invalid";
                        break;
                }

                if (!m->has_ledgerhash())
                    info += ", no hash specified";

                JLOG(pJournal_.warn())
                    << "processLedgerRequest: getNodeFat with nodeId " << nodeID
                    << " and ledger info type " << info << " throws exception: " << e.what();
            }
        }

        JLOG(pJournal_.debug()) << "processLedgerRequest: Got request for " << m->nodeids_size()
                                << " distinct node IDs at depth " << queryDepth << ", return "
                                << ledgerData.nodes_size() << " nodes, " << budget.spent()
                                << " bytes";
    }

    if (ledgerData.nodes_size() == 0)
        return;

    // Every node reply is charged by its size, so a large reply costs the same whether the request
    // was relayed or not.
    auto const reply{std::make_shared<Message>(ledgerData, protocol::mtLEDGER_DATA)};
    if (!m->has_requestcookie())
    {
        sendChargedReply(reply, "TMGetLedger: reply size");
        return;
    }
    if (auto const fee{sendChargedReply(reply, "TMGetLedger: relayed reply size")}; fee.cost() > 0)
        servedRelayedBalance_.lock()->add(fee.cost(), stopwatch().now());
}

// Differential pricing helper.  Returns only the *dynamic* component
// of the per-message charge — the base `kFeeModerateBurdenPeer` is
// applied at admission time in `onMessage(TMGetObjectByHash)` so a
// high traffic client pays for the message regardless of when (or
// whether) the worker runs.
//
// Dynamic charge model:
//
//   billable       = max(0, requested - kFreeObjectsPerRequest)
//   missed         = max(0, requested - found)
//   billableMisses = min(missed, billable)        // misses billed first
//   billableHits   = billable - billableMisses
//   sizeBand       = (requested >  kBandMediumMax) ? kCostBandLarge
//                  : (requested >  kBandSmallMax)  ? kCostBandMedium
//                                                  : kCostBandSmall
//   dynamic        = billableHits   * kCostPerLookupHit
//                  + billableMisses * kCostPerLookupMiss
//                  + sizeBand
//
// Misses are billed first against the billable budget because a node store
// seek dominates a cache hit and because invalid hashes are ~100% miss by construction.
resource::Charge
PeerImp::computeGetObjectByHashFee(int const requested, int const found)
{
    int const billable = std::max(0, requested - static_cast<int>(tuning::kFreeObjectsPerRequest));
    // Clamp `missed` so a future caller passing found > requested cannot
    // produce a negative value that flips the hits/misses split.
    int const missed = std::max(0, requested - found);
    int const billableMisses = std::min(missed, billable);
    int const billableHits = billable - billableMisses;

    int sizeBand = tuning::kCostBandSmall;
    if (requested > tuning::kBandMediumMax)
    {
        sizeBand = tuning::kCostBandLarge;
    }
    else if (requested > tuning::kBandSmallMax)
    {
        sizeBand = tuning::kCostBandMedium;
    }

    int const dynamic = (billableHits * tuning::kCostPerLookupHit) +
        (billableMisses * tuning::kCostPerLookupMiss) + sizeBand;

    return resource::Charge(dynamic, "GetObject differential");
}

std::vector<PeerRequests<Peer::ObjectRequest>::Answer>
PeerImp::takeObjectRequests(std::span<Peer::ObjectRequest const> const requests)
{
    return objectRequests_.takeEach(requests);
}

std::chrono::seconds
PeerImp::objectRequestTimeout(protocol::TMGetObjectByHash::ObjectType const type)
{
    return type == protocol::TMGetObjectByHash::otFETCH_PACK
        ? tuning::kFetchPackRequestTimeout
        : PeerRequests<ObjectRequest>::kTimeout;
}

resource::Charge
PeerImp::computeOversizedGetObjectByHashFee(bool const query, std::size_t const limit)
{
    auto const objects{static_cast<std::int32_t>(limit)};
    auto const limitFee{computeGetObjectByHashFee(objects, query ? 0 : objects)};
    return resource::Charge{
        limitFee.cost() + resource::kFeeInvalidData.cost(), "oversized get object"};
}

resource::Charge
PeerImp::computeReplyBytesFee(std::size_t const replyBytes)
{
    // The largest reply that can be sent is charged a cost that fits a resource::Charge.
    static_assert(
        kMaximumMessageSize / tuning::kReplyBytesPerUnit <=
        static_cast<std::size_t>(std::numeric_limits<resource::Charge::value_type>::max()));

    if (replyBytes <= tuning::kFreeReplyBytes)
        return resource::Charge{0, "reply size"};

    auto const billableBytes{replyBytes - tuning::kFreeReplyBytes};
    auto const units{(billableBytes + tuning::kReplyBytesPerUnit - 1) / tuning::kReplyBytesPerUnit};
    return resource::Charge{static_cast<resource::Charge::value_type>(units), "reply size"};
}

resource::Charge
PeerImp::computeRelayedRequestFee(std::size_t const nodeIds)
{
    auto const units{tuning::kRelayedRequestBaseUnits + (nodeIds / tuning::kRelayedNodeIdsPerUnit)};
    return resource::kFeeTrivialPeer * static_cast<resource::Charge::value_type>(units);
}

resource::Charge
PeerImp::sendChargedReply(std::shared_ptr<Message> const& reply, std::string_view const context)
{
    auto const fee{computeReplyBytesFee(reply->getBufferSize())};
    if (fee.cost() > 0)
        charge(fee, std::string{context});
    send(reply);
    return fee;
}

resource::Charge
PeerImp::computeUnrequestedFee(std::int32_t const entries)
{
    auto const sizeFee{computeGetObjectByHashFee(entries, entries)};
    return sizeFee > resource::kFeeUselessData ? sizeFee : resource::kFeeUselessData;
}

void
PeerImp::chargeUnrequested(std::int32_t const entries, std::string const& reason)
{
    JLOG(pJournal_.debug()) << reason << " from peer " << id_;
    fee_.raiseTo(computeUnrequestedFee(entries), reason);
}

int
PeerImp::getScore(bool haveItem) const
{
    // Random component of score, used to break ties and avoid
    // overloading the "best" peer
    static int const kSpRandomMax = 9999;

    // Score for being very likely to have the thing we are
    // look for; should be roughly spRandomMax
    static int const kSpHaveItem = 10000;

    // Score reduction for each millisecond of latency; should
    // be roughly spRandomMax divided by the maximum reasonable
    // latency
    static int const kSpLatency = 30;

    // Penalty for unknown latency; should be roughly spRandomMax
    static int const kSpNoLatency = 8000;

    int score = randInt(kSpRandomMax);

    if (haveItem)
        score += kSpHaveItem;

    std::optional<std::chrono::milliseconds> latency;
    {
        std::scoped_lock const sl(recentLock_);
        latency = latency_;
    }

    if (latency)
    {
        score -= latency->count() * kSpLatency;
    }
    else
    {
        score -= kSpNoLatency;
    }

    return score;
}

bool
PeerImp::isHighLatency() const
{
    std::scoped_lock const sl(recentLock_);
    return latency_ >= kPeerHighLatency;
}

void
PeerImp::Metrics::addMessage(std::uint64_t bytes)
{
    using namespace std::chrono_literals;
    std::unique_lock const lock{mutex_};

    totalBytes_ += bytes;
    accumBytes_ += bytes;
    auto const timeElapsed = ClockType::now() - intervalStart_;
    auto const timeElapsedInSecs = std::chrono::duration_cast<std::chrono::seconds>(timeElapsed);

    if (timeElapsedInSecs >= 1s)
    {
        auto const avgBytes = accumBytes_ / timeElapsedInSecs.count();
        rollingAvg_.push_back(avgBytes);

        auto const totalBytes = std::accumulate(rollingAvg_.begin(), rollingAvg_.end(), 0ull);
        rollingAvgBytes_ = totalBytes / rollingAvg_.size();

        intervalStart_ = ClockType::now();
        accumBytes_ = 0;
    }
}

std::uint64_t
PeerImp::Metrics::averageBytes() const
{
    std::shared_lock const lock{mutex_};
    return rollingAvgBytes_;
}

std::uint64_t
PeerImp::Metrics::totalBytes() const
{
    std::shared_lock const lock{mutex_};
    return totalBytes_;
}

}  // namespace xrpl
