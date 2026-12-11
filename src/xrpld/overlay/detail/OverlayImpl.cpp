#include <xrpld/overlay/detail/OverlayImpl.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/app/misc/ValidatorSite.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/ConnectAttempt.h>
#include <xrpld/overlay/detail/Handshake.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolVersion.h>
#include <xrpld/overlay/detail/TrafficCount.h>
#include <xrpld/overlay/detail/Tuning.h>
#include <xrpld/peerfinder/PeerfinderManager.h>
#include <xrpld/rpc/ServerHandler.h>
#include <xrpld/rpc/handlers/admin/status/GetCounts.h>
#include <xrpld/rpc/json_body.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Resolver.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/make_SSLContext.h>
#include <xrpl/basics/random.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/core/LexicalCast.h>
#include <xrpl/beast/insight/Collector.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/net/IPAddressConversion.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/rfc2616.h>
#include <xrpl/beast/utility/PropertyStream.h>
#include <xrpl/beast/utility/WrappedSink.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/config/BasicConfig.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/Job.h>
#include <xrpl/json/json_value.h>
#include <xrpl/peerfinder/Config.h>
#include <xrpl/peerfinder/Slot.h>
#include <xrpl/peerfinder/make_Manager.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/UOVKey.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/server/SimpleWriter.h>
#include <xrpl/server/Wallet.h>
#include <xrpl/server/Writer.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/lexical_cast/bad_lexical_cast.hpp>
#include <boost/lexical_cast/try_lexical_convert.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl {

namespace detail {

std::vector<protocol::TMManifests>
splitManifests(std::vector<std::string> manifests, std::size_t budget, std::size_t maxEntries)
{
    std::vector<protocol::TMManifests> messages;
    std::size_t used = 0;
    for (auto& manifest : manifests)
    {
        auto const size = manifest.size() + kManifestFramingBytes;
        if (messages.empty() || used + size > budget ||
            static_cast<std::size_t>(messages.back().list_size()) >= maxEntries)
        {
            messages.emplace_back();
            used = 0;
        }
        messages.back().add_list()->set_stobject(std::move(manifest));
        used += size;
    }
    return messages;
}

}  // namespace detail

namespace crawl_options {
static constexpr auto kDisabled = 0;
static constexpr auto kOverlay = (1 << 0);
static constexpr auto kServerInfo = (1 << 1);
static constexpr auto kServerCounts = (1 << 2);
static constexpr auto kUnl = (1 << 3);
}  // namespace crawl_options

//------------------------------------------------------------------------------

OverlayImpl::Child::Child(OverlayImpl& overlay) : overlay_(overlay)
{
}

OverlayImpl::Child::~Child()
{
    overlay_.remove(*this);
}

//------------------------------------------------------------------------------

OverlayImpl::Timer::Timer(OverlayImpl& overlay) : Child(overlay), timer(overlay_.ioContext_)
{
}

void
OverlayImpl::Timer::stop()
{
    // This method is only ever called from the same strand that calls
    // Timer::on_timer, ensuring they never execute concurrently.
    stopping = true;
    timer.cancel();
}

void
OverlayImpl::Timer::asyncWait()
{
    timer.expires_after(std::chrono::seconds(1));
    timer.async_wait(
        boost::asio::bind_executor(
            overlay_.strand_,
            [self = shared_from_this()](ErrorCode const& ec) { self->onTimer(ec); }));
}

void
OverlayImpl::Timer::onTimer(ErrorCode ec)
{
    if (ec || stopping)
    {
        if (ec && ec != boost::asio::error::operation_aborted)
        {
            JLOG(overlay_.journal_.error()) << "on_timer: " << ec.message();
        }
        return;
    }

    overlay_.peerFinder_->oncePerSecond();
    overlay_.sendEndpoints();
    overlay_.autoConnect();
    if (overlay_.app_.config().txReduceRelayEnable)
        overlay_.sendTxQueue();

    if ((++overlay_.timerCount_ % tuning::kCheckIdlePeers) == 0)
        overlay_.deleteIdlePeers();

    asyncWait();
}

//------------------------------------------------------------------------------

OverlayImpl::OverlayImpl(
    Application& app,
    Setup setup,
    ServerHandler& serverHandler,
    resource::Manager& resourceManager,
    Resolver& resolver,
    boost::asio::io_context& ioContext,
    BasicConfig const& config,
    beast::insight::Collector::Ptr const& collector)
    : app_(app)
    , ioContext_(ioContext)
    , work_(std::in_place, boost::asio::make_work_guard(ioContext_))
    , strand_(boost::asio::make_strand(ioContext_))
    , setup_(std::move(setup))
    , journal_(app_.getJournal("Overlay"))
    , serverHandler_(serverHandler)
    , resourceManager_(resourceManager)
    , store_(app_.getJournal("PeerFinder"))
    , peerFinder_(
          peer_finder::makeManager(
              ioContext,
              stopwatch(),
              app_.getJournal("PeerFinder"),
              store_,
              collector))
    , resolver_(resolver)
    , nextId_(1)
    , slots_(app, *this, app.config())
    , manifestLookup_(
          app_.getValidatorManifests(),
          app_.getValidators(),
          app_.getJobQueue(),
          app_.getJournal("ManifestLookup"))
    , stats_(
          [this] { collectMetrics(); },
          collector,
          [counts = traffic_.getCounts(), collector] {
              std::unordered_map<TrafficCount::Category, TrafficGauges> ret;

              for (auto const& pair : counts)
                  ret.emplace(pair.first, TrafficGauges(pair.second.name, collector));

              return ret;
          }())
{
    store_.open(config);
    beast::PropertyStream::Source::add(peerFinder_.get());
}

Handoff
OverlayImpl::onHandoff(
    std::unique_ptr<StreamType>&& streamPtr,
    HttpRequestType&& request,
    EndpointType remoteEndpoint)
{
    auto const id = nextId_++;
    auto const peerJournal = app_.getJournal("Peer");
    beast::WrappedSink sink(peerJournal.sink(), makePrefix(id));
    beast::Journal const journal(sink);

    Handoff handoff;
    if (processRequest(request, handoff))
        return handoff;
    if (!isPeerUpgrade(request))
        return handoff;

    handoff.moved = true;

    JLOG(journal.debug()) << "Peer connection upgrade from " << remoteEndpoint;

    ErrorCode ec;
    auto const localEndpoint(streamPtr->next_layer().socket().local_endpoint(ec));
    if (ec)
    {
        JLOG(journal.debug()) << remoteEndpoint << " failed: " << ec.message();
        return handoff;
    }

    auto consumer =
        resourceManager_.newInboundEndpoint(beast::IPAddressConversion::fromAsio(remoteEndpoint));
    if (consumer.disconnect(journal))
        return handoff;

    auto const [slot, result] = peerFinder_->newInboundSlot(
        beast::IPAddressConversion::fromAsio(localEndpoint),
        beast::IPAddressConversion::fromAsio(remoteEndpoint));

    if (slot == nullptr)
    {
        // connection refused either IP limit exceeded or self-connect
        handoff.moved = false;
        JLOG(journal.debug()) << "Peer " << remoteEndpoint << " refused, " << to_string(result);
        return handoff;
    }

    // Validate HTTP request

    {
        auto const types = beast::rfc2616::splitCommas(request["Connect-As"]);
        if (std::ranges::find_if(types, [](std::string const& s) {
                return boost::iequals(s, "peer");
            }) == types.end())
        {
            handoff.moved = false;
            handoff.response = makeRedirectResponse(slot, request, remoteEndpoint.address());
            handoff.keepAlive = beast::rfc2616::isKeepAlive(request);
            return handoff;
        }
    }

    auto const negotiatedVersion = negotiateProtocolVersion(request["Upgrade"]);
    if (!negotiatedVersion)
    {
        peerFinder_->onClosed(slot);
        handoff.moved = false;
        handoff.response = makeErrorResponse(
            slot, request, remoteEndpoint.address(), "Unable to agree on a protocol version");
        handoff.keepAlive = false;
        return handoff;
    }

    auto const sharedValue = makeSharedValue(*streamPtr, journal);
    if (!sharedValue)
    {
        peerFinder_->onClosed(slot);
        handoff.moved = false;
        handoff.response =
            makeErrorResponse(slot, request, remoteEndpoint.address(), "Incorrect security cookie");
        handoff.keepAlive = false;
        return handoff;
    }

    try
    {
        auto const publicKey = verifyHandshake(
            request,
            *sharedValue,
            setup_.networkID,
            setup_.publicIp,
            remoteEndpoint.address(),
            app_);

        consumer.setPublicKey(publicKey);

        {
            // The node gets a reserved slot if it is in our cluster
            // or if it has a reservation.
            bool const reserved = app_.getCluster().isMember(publicKey) ||
                app_.getPeerReservations().contains(publicKey);
            auto const result = peerFinder_->activate(slot, publicKey, reserved);
            if (result != peer_finder::Result::Success)
            {
                peerFinder_->onClosed(slot);
                JLOG(journal.debug())
                    << "Peer " << remoteEndpoint << " redirected, " << to_string(result);
                handoff.moved = false;
                handoff.response = makeRedirectResponse(slot, request, remoteEndpoint.address());
                handoff.keepAlive = false;
                return handoff;
            }
        }

        auto const peer = std::make_shared<PeerImp>(
            app_,
            id,
            slot,
            std::move(request),
            publicKey,
            *negotiatedVersion,
            consumer,
            std::move(streamPtr),
            *this);
        {
            // As we are not on the strand, run() must be called
            // while holding the lock, otherwise new I/O can be
            // queued after a call to stop().
            std::scoped_lock const lock(mutex_);
            {
                auto const result = peers_.emplace(peer->slot(), peer);
                XRPL_ASSERT(result.second, "xrpl::OverlayImpl::onHandoff : peer is inserted");
                (void)result.second;
            }
            list_.emplace(peer.get(), peer);

            peer->run();
        }
        handoff.moved = true;
        return handoff;
    }
    catch (std::exception const& e)
    {
        JLOG(journal.debug()) << "Peer " << remoteEndpoint << " fails handshake (" << e.what()
                              << ")";

        peerFinder_->onClosed(slot);
        handoff.moved = false;
        handoff.response = makeErrorResponse(slot, request, remoteEndpoint.address(), e.what());
        handoff.keepAlive = false;
        return handoff;
    }
}

//------------------------------------------------------------------------------

bool
OverlayImpl::isPeerUpgrade(HttpRequestType const& request)
{
    if (!isUpgrade(request))
        return false;
    auto const versions = parseProtocolVersions(request["Upgrade"]);
    return !versions.empty();
}

std::string
OverlayImpl::makePrefix(std::uint32_t id)
{
    std::stringstream ss;
    ss << "[" << std::setfill('0') << std::setw(3) << id << "] ";
    return ss.str();
}

std::shared_ptr<Writer>
OverlayImpl::makeRedirectResponse(
    std::shared_ptr<peer_finder::Slot> const& slot,
    HttpRequestType const& request,
    AddressType remoteAddress)
{
    boost::beast::http::response<JsonBody> msg;
    msg.version(request.version());
    msg.result(boost::beast::http::status::service_unavailable);
    msg.insert("Server", build_info::getFullVersionString());
    {
        std::ostringstream ostr;
        ostr << remoteAddress;
        msg.insert("Remote-Address", ostr.str());
    }
    msg.insert("Content-Type", "application/json");
    msg.insert(boost::beast::http::field::connection, "close");
    msg.body() = json::ValueType::Object;
    {
        json::Value& ips = (msg.body()["peer-ips"] = json::ValueType::Array);
        for (auto const& _ : peerFinder_->redirect(slot))
            ips.append(_.address.toString());
    }
    msg.prepare_payload();
    return std::make_shared<SimpleWriter>(msg);
}

std::shared_ptr<Writer>
OverlayImpl::makeErrorResponse(
    std::shared_ptr<peer_finder::Slot> const& slot,
    HttpRequestType const& request,
    AddressType remoteAddress,
    std::string const& text)
{
    boost::beast::http::response<boost::beast::http::empty_body> msg;
    msg.version(request.version());
    msg.result(boost::beast::http::status::bad_request);
    msg.reason("Bad Request (" + text + ")");
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Remote-Address", remoteAddress.to_string());
    msg.insert(boost::beast::http::field::connection, "close");
    msg.prepare_payload();
    return std::make_shared<SimpleWriter>(msg);
}

//------------------------------------------------------------------------------

void
OverlayImpl::connect(beast::ip::Endpoint const& remoteEndpoint)
{
    XRPL_ASSERT(work_, "xrpl::OverlayImpl::connect : work is set");

    auto usage = resourceManager().newOutboundEndpoint(remoteEndpoint);
    if (usage.disconnect(journal_))
    {
        JLOG(journal_.info()) << "Over resource limit: " << remoteEndpoint;
        return;
    }

    auto const [slot, result] = peerFinder().newOutboundSlot(remoteEndpoint);
    if (slot == nullptr)
    {
        JLOG(journal_.debug()) << "Connect: No slot for " << remoteEndpoint << ": "
                               << to_string(result);
        return;
    }

    auto const p = std::make_shared<ConnectAttempt>(
        app_,
        ioContext_,
        beast::IPAddressConversion::toAsioEndpoint(remoteEndpoint),
        usage,
        setup_.context,
        nextId_++,
        slot,
        app_.getJournal("Peer"),
        *this);

    std::scoped_lock const lock(mutex_);
    list_.emplace(p.get(), p);
    p->run();
}

//------------------------------------------------------------------------------

// Adds a peer that is already handshaked and active
void
OverlayImpl::addActive(std::shared_ptr<PeerImp> const& peer)
{
    beast::WrappedSink sink{journal_.sink(), peer->prefix()};
    beast::Journal const journal{sink};

    std::scoped_lock const lock(mutex_);

    {
        auto const result = peers_.emplace(peer->slot(), peer);
        XRPL_ASSERT(result.second, "xrpl::OverlayImpl::addActive : peer is inserted");
        (void)result.second;
    }

    {
        auto const result = ids_.emplace(
            std::piecewise_construct, std::make_tuple(peer->id()), std::make_tuple(peer));
        XRPL_ASSERT(result.second, "xrpl::OverlayImpl::addActive : peer ID is inserted");
        (void)result.second;
    }

    list_.emplace(peer.get(), peer);

    JLOG(journal.debug()) << "activated";

    // As we are not on the strand, run() must be called
    // while holding the lock, otherwise new I/O can be
    // queued after a call to stop().
    peer->run();
}

void
OverlayImpl::remove(std::shared_ptr<peer_finder::Slot> const& slot)
{
    std::scoped_lock const lock(mutex_);
    auto const iter = peers_.find(slot);
    XRPL_ASSERT(iter != peers_.end(), "xrpl::OverlayImpl::remove : valid input");
    peers_.erase(iter);
}

// Well-known high-capacity servers to bootstrap from when [ips] and [ips_fixed] are empty.
static constexpr auto kDefaultBootstrapIps = std::to_array<std::string_view>({
    "r.ripple.com 51235",          // Ripple Labs Inc. - https://ripple.com
    "hubs.xrpkuwait.com 51235",    // @Xrpkuwait - https://xrpkuwait.com
    "hub.xrpl-commons.org 51235",  // XRPL Commons - https://xrpl-commons.org
});

// Resolved names without an explicit port get the default peer port.
static std::vector<beast::ip::Endpoint>
withDefaultPeerPort(std::vector<beast::ip::Endpoint> const& addresses)
{
    std::vector<beast::ip::Endpoint> endpoints;
    endpoints.reserve(addresses.size());
    for (auto const& addr : addresses)
        endpoints.push_back(addr.port() == 0 ? addr.atPort(kDefaultPeerPort) : addr);
    return endpoints;
}

void
OverlayImpl::start()
{
    peer_finder::Config const config = peer_finder::makeConfig(
        app_.config(),
        serverHandler_.setup().overlay.port(),
        app_.getValidationPublicKey().has_value(),
        setup_.ipLimit,
        setup_.verifyEndpoints);

    peerFinder_->setConfig(config);
    peerFinder_->start();

    // Standalone servers (including unit tests) never connect to peers, so skip the DNS lookups.
    if (!app_.config().standalone())
    {
        // Populate our boot cache: if there are no entries in [ips] then we use
        // the entries in [ips_fixed], falling back to the well-known defaults.
        auto bootstrapIps = app_.config().ips.empty() ? app_.config().ipsFixed : app_.config().ips;
        if (bootstrapIps.empty())
            bootstrapIps.assign(kDefaultBootstrapIps.begin(), kDefaultBootstrapIps.end());

        resolver_.resolve(
            bootstrapIps,
            [this](std::string const& name, std::vector<beast::ip::Endpoint> const& addresses) {
                std::vector<std::string> ips;
                ips.reserve(addresses.size());
                for (auto const& endpoint : withDefaultPeerPort(addresses))
                    ips.push_back(to_string(endpoint));

                std::string const base("config: ");
                if (!ips.empty())
                    peerFinder_->addFallbackStrings(base + name, ips);
            });

        // Add the ips_fixed from the xrpld.cfg file
        if (!app_.config().ipsFixed.empty())
        {
            resolver_.resolve(
                app_.config().ipsFixed,
                [this](std::string const& name, std::vector<beast::ip::Endpoint> const& addresses) {
                    auto const ips = withDefaultPeerPort(addresses);
                    if (!ips.empty())
                        peerFinder_->addFixedPeer(name, ips);
                });
        }
    }

    auto const timer = std::make_shared<Timer>(*this);
    std::scoped_lock const lock(mutex_);
    list_.emplace(timer.get(), timer);
    timer_ = timer;
    timer->asyncWait();
}

void
OverlayImpl::stop()
{
    boost::asio::dispatch(strand_, [this] { stopChildren(); });
    {
        std::unique_lock<decltype(mutex_)> lock(mutex_);
        cond_.wait(lock, [this] { return list_.empty(); });
    }
    peerFinder_->stop();
}

//------------------------------------------------------------------------------
//
// PropertyStream
//
//------------------------------------------------------------------------------

void
OverlayImpl::onWrite(beast::PropertyStream::Map& stream)
{
    // Manifest intake queue metrics. Snapshot under the queue mutex in a single
    // standalone lock (never nested with another) so an operator can tune the
    // kMaxManifestQueue* caps and observe the two drop paths. Peak size is the
    // one value needed to size the caps; the counts show sustained pressure.
    {
        std::scoped_lock const lock(manifestQueueMutex_);
        stream["manifest_queue_peak_size"] = manifestQueueHighWater_;
        stream["manifest_overflow_drops"] = manifestOverflowCount_;
        stream["manifest_dead_peer_drops"] = manifestDeadPeerDrops_;
        stream["manifest_per_peer_cap_hits"] = manifestPerPeerCapHits_;
    }

    beast::PropertyStream::Set set("traffic", stream);
    auto const stats = traffic_.getCounts();
    for (auto const& pair : stats)
    {
        beast::PropertyStream::Map item(set);
        item["category"] = pair.second.name;
        item["bytes_in"] = std::to_string(pair.second.bytesIn.load());
        item["messages_in"] = std::to_string(pair.second.messagesIn.load());
        item["bytes_out"] = std::to_string(pair.second.bytesOut.load());
        item["messages_out"] = std::to_string(pair.second.messagesOut.load());
    }
}

//------------------------------------------------------------------------------
/**
 * A peer has connected successfully
 * This is called after the peer handshake has been completed and during
 * peer activation. At this point, the peer address and the public key
 * are known.
 */
void
OverlayImpl::activate(std::shared_ptr<PeerImp> const& peer)
{
    beast::WrappedSink sink{journal_.sink(), peer->prefix()};
    beast::Journal const journal{sink};

    // Now track this peer
    {
        std::scoped_lock const lock(mutex_);
        auto const result(ids_.emplace(
            std::piecewise_construct, std::make_tuple(peer->id()), std::make_tuple(peer)));
        XRPL_ASSERT(result.second, "xrpl::OverlayImpl::activate : peer ID is inserted");
        (void)result.second;
    }

    JLOG(journal.debug()) << "activated";

    // We just accepted this peer so we have non-zero active peers
    XRPL_ASSERT(size(), "xrpl::OverlayImpl::activate : nonzero peers");
}

void
OverlayImpl::onPeerDeactivate(Peer::ID id)
{
    {
        std::scoped_lock const lock(mutex_);
        ids_.erase(id);
    }
    // Reset per-peer manifest state on disconnect.
    std::scoped_lock const lock(manifestQueueMutex_);
    manifestQueueByPeer_.erase(id);
}

void
OverlayImpl::enqueueManifests(
    std::shared_ptr<protocol::TMManifests> const& m,
    std::shared_ptr<PeerImp> const& from,
    std::size_t bytes)
{
    bool startJob = false;
    auto const fromId = from->id();
    // Per-peer cap on queued messages (count, not
    // entries); global caps bound total memory.
    auto const perPeerCap = tuning::kMaxManifestQueuedPerPeer;
    bool perPeerCapExceeded = false;

    // Overflow log values snapshotted under the lock and emitted after it is
    // released: the overflow path fires precisely during a flood, the
    // contention this change exists to relieve, so the lock must not be held
    // across the log call. overflowDropped != 0 gates the (rate-limited) log.
    std::size_t overflowDropped = 0;
    std::size_t overflowQueued = 0;
    std::size_t overflowBytes = 0;
    {
        std::scoped_lock const lock(manifestQueueMutex_);

        // Per-peer quota, checked before globals. Excess is rejected, not
        // enqueued. Looked up rather than default-inserted so a message that
        // is then tail-dropped leaves no zero-count entry behind.
        auto const peerIt = manifestQueueByPeer_.find(fromId);
        if (peerIt != manifestQueueByPeer_.end() && peerIt->second.queued >= perPeerCap)
        {
            ++manifestPerPeerCapHits_;
            perPeerCapExceeded = true;
        }
        // Tail-drop when either bound is reached: the message-count cap or the
        // byte budget. The per-message wire size is already capped at ingress,
        // but the count cap alone would still permit many GiB of queued
        // payload, so the byte budget is the memory guard that matters. Either
        // bound reached means a sustained flood, surfaced via the counter.
        else if (
            manifestQueue_.size() >= tuning::kMaxManifestQueue ||
            manifestQueueBytes_ + bytes > tuning::kMaxManifestQueueBytes)
        {
            ++manifestOverflowCount_;
            if (manifestOverflowCount_ % tuning::kManifestOverflowLogInterval == 1)
            {
                // Snapshot the values; emit the warn line after unlocking.
                overflowDropped = manifestOverflowCount_;
                overflowQueued = manifestQueue_.size();
                overflowBytes = manifestQueueBytes_;
            }
        }
        else
        {
            manifestQueue_.push({.message = m, .from = from, .fromId = fromId, .bytes = bytes});
            manifestQueueBytes_ += bytes;
            ++manifestQueueByPeer_[fromId].queued;
            manifestQueueHighWater_ = std::max(manifestQueueHighWater_, manifestQueue_.size());

            if (!manifestJobRunning_)
            {
                manifestJobRunning_ = true;
                startJob = true;
            }
        }
    }

    // Only the flooder pays: one flat charge per rejected message. Whether the
    // sender is disconnected is left to the resource manager's accumulation
    // and decay, as for every other message type, so a sustained flood is
    // dropped within seconds while a peer that overflows by a few messages
    // during a drain stall is not.
    if (perPeerCapExceeded)
    {
        from->charge(resource::kFeeHeavyBurdenPeer, "manifest intake per-peer cap");
    }

    if (overflowDropped != 0)
    {
        JLOG(journal_.warn()) << "Manifests: intake queue full (" << overflowQueued
                              << " message(s), " << overflowBytes << " byte(s)); dropped "
                              << overflowDropped << " message(s), this one " << bytes << " byte(s)";
    }

    if (startJob)
    {
        armManifestDrainJob();
    }
}

void
OverlayImpl::armManifestDrainJob()
{
    // addJob fails only once the JobQueue has
    // stopped; clear the gate anyway so no
    // failure mode can wedge intake.
    if (!app_.getJobQueue().addJob(JtManifest, "RcvManifests", [this] { processManifestQueue(); }))
    {
        JLOG(journal_.debug()) << "Manifests: drain job rejected";
        std::scoped_lock const lock(manifestQueueMutex_);
        manifestJobRunning_ = false;
    }
}

void
OverlayImpl::processManifestQueue()
{
    // Aggregate counters for this drain pass, so the pass emits a single
    // summary line rather than one per message. All are plain integer ops
    // updated under the pop lock, so aggregating them adds no extra lock
    // acquisition and no per-message logging.
    std::size_t itemsDrained = 0;
    std::size_t manifestsDrained = 0;
    std::size_t maxDepth = 0;
    std::size_t deadPeerDrops = 0;

    // Process at most kManifestDrainBatch items before yielding this worker
    // back to the pool. Counts every popped item (including messages skipped
    // because their peer disconnected) so a queue full of dead-peer entries
    // can't pin the thread either.
    std::size_t processedThisBatch = 0;
    bool reArm = false;

    // Safety net: an escaping exception
    // must not leave the gate set.
    ScopeFail const clearGate([this] {
        std::scoped_lock const lock(manifestQueueMutex_);
        manifestJobRunning_ = false;
    });

    // Wall-clock start of this pass, for the elapsed bound checked at the batch
    // boundary below (kManifestDrainMaxElapsed).
    auto const drainStart = std::chrono::steady_clock::now();

    for (;;)
    {
        // Yield if the JobQueue is stopping. Application::stop() stops the
        // JobQueue (which waits for this running job) before it stops the
        // overlay's peers, so an unbounded drain that keeps consuming messages
        // from still-active peers could block shutdown indefinitely. On the
        // stop signal, leave any remainder in the queue and return: it holds
        // no peer references (QueuedManifest::from is a weak_ptr) and is
        // released when the overlay tears the queue down moments later.
        if (app_.getJobQueue().isStopping())
        {
            std::scoped_lock const lock(manifestQueueMutex_);
            manifestJobRunning_ = false;
            break;
        }

        // Batch boundary: hand the worker back to the pool so other jobs can
        // interleave under a sustained flood. The pass ends at whichever bound
        // is reached first: kManifestDrainBatch messages, or
        // kManifestDrainMaxElapsed of wall-clock. Bounding wall-clock too means
        // a burst of slow-to-verify manifests can't hold the worker long enough
        // to overshoot the JtManifest load target even while under the count
        // cap. If work remains, keep the gate set and re-arm a follow-up
        // JtManifest job below; otherwise reset the gate. Under normal load the
        // queue empties before either bound, so the whole queue is drained in
        // one pass with no re-arm.
        if (processedThisBatch == tuning::kManifestDrainBatch ||
            std::chrono::steady_clock::now() - drainStart >= tuning::kManifestDrainMaxElapsed)
        {
            std::scoped_lock const lock(manifestQueueMutex_);
            if (manifestQueue_.empty())
            {
                manifestJobRunning_ = false;
            }
            else
            {
                // manifestJobRunning_ stays true across the hand-off
                reArm = true;
            }
            break;
        }

        QueuedManifest item;
        {
            std::scoped_lock const lock(manifestQueueMutex_);
            if (manifestQueue_.empty())
            {
                manifestJobRunning_ = false;
                break;
            }
            // Depth observed while this item is still queued, read under the
            // lock we already hold for the pop (no second acquisition).
            maxDepth = std::max(maxDepth, manifestQueue_.size());
            item = std::move(manifestQueue_.front());
            manifestQueue_.pop();
            manifestQueueBytes_ -= item.bytes;
            // Release this peer's slot; erase the entry once its queued count
            // is zero. The entry may already be gone if the peer disconnected
            // while the message was queued.
            if (auto const peerIt = manifestQueueByPeer_.find(item.fromId);
                peerIt != manifestQueueByPeer_.end())
            {
                if (peerIt->second.queued > 0)
                    --peerIt->second.queued;
                if (peerIt->second.queued == 0)
                    manifestQueueByPeer_.erase(peerIt);
            }
        }
        ++processedThisBatch;

        // The sending peer may have disconnected while the message was queued.
        // Lock the weak_ptr; if the peer is gone, skip the message rather than
        // resurrect it. onManifests needs a live peer for its journal and to
        // charge the sender.
        auto const from = item.from.lock();
        if (!from)
        {
            ++deadPeerDrops;
            continue;
        }

        ++itemsDrained;
        manifestsDrained += static_cast<std::size_t>(item.message ? item.message->list_size() : 0);

        // Never let a single message's failure escape the drain loop: an
        // exception here would skip the manifestJobRunning_ reset below and
        // permanently wedge the gate, silently stalling all future manifest
        // intake. Log and move on to the next queued message instead.
        // Time one message: a downstream stall (DB/lock)
        // pins this worker; batch caps miss in-message time.
        auto const processStart = std::chrono::steady_clock::now();
        try
        {
            onManifests(item.message, from);
        }
        catch (std::exception const& e)
        {
            JLOG(journal_.warn()) << "Manifests: processing exception: " << e.what();
        }
        // Surfaces an in-message stall the batch caps miss.
        if (auto const elapsed = std::chrono::steady_clock::now() - processStart;
            elapsed >= tuning::kManifestSlowProcessWarn)
        {
            JLOG(journal_.warn())
                << "Manifests: slow processing "
                << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                << "ms for one message from peer " << from->id();
        }
    }

    // Fold this pass's dead-peer skips into the cumulative counter so an
    // operator can see the drop path that fires under reconnect storms. Only
    // acquire the lock when there is something to add.
    if (deadPeerDrops != 0)
    {
        std::scoped_lock const lock(manifestQueueMutex_);
        manifestDeadPeerDrops_ += deadPeerDrops;
    }

    // One line per drain pass: how much this single JtManifest job chewed
    // through, how many messages were dropped because their peer had gone, and
    // how deep the intake queue backed up while it ran.
    if (itemsDrained != 0 || deadPeerDrops != 0)
    {
        JLOG(journal_.debug()) << "Manifests: drained " << itemsDrained << " message(s), "
                               << manifestsDrained << " manifest(s), " << deadPeerDrops
                               << " dead-peer drop(s), max queue depth " << maxDepth;
    }

    // Re-arm outside the lock: the queue was non-empty at the batch boundary
    // and the gate is still set, so this posts the follow-up job.
    if (reArm)
    {
        armManifestDrainJob();
    }
}

void
OverlayImpl::onManifests(
    std::shared_ptr<protocol::TMManifests> const& m,
    std::shared_ptr<PeerImp> const& from)
{
    auto const& journal = from->pJournal();

    // Process every trusted manifest, but stop processing untrusted ones once
    // the configured untrusted count has been handled, so the work stays
    // bounded. Trusted manifests are always processed: dropping one would delay
    // a validator key rotation reaching this node. The scan itself is not
    // count-capped: a peer's connect-time message carries all of its trusted
    // manifests, which may exceed this node's max_trusted_count, and the list
    // is shuffled, so a count cap could skip a trusted rotation. The scan is
    // bounded by the ingress byte cap (kMaxManifestsMessageBytes) and the
    // entries bound of PeerImp::onMessage instead.
    auto const maxUntrusted = untrustedManifestCount(app_.config().maxUntrustedCount);
    auto const total = static_cast<std::size_t>(m->list_size());
    std::size_t untrusted = 0;
    std::size_t throttled = 0;
    bool skippedUntrusted = false;
    bool malformed = false;

    std::vector<std::string> relay;
    bool const uovEnabled = app_.getLedgerMaster().isUovEnabled();

    for (std::size_t i = 0; i < total; ++i)
    {
        auto& s = m->list().Get(i).stobject();

        if (auto mo = deserializeManifest(s, journal))
        {
            // A uov master key signs only for a uov signing key.
            if (!validatorKeysEnabled(*mo, true))
            {
                JLOG(journal.debug()) << "Manifest: a key of a type that is not accepted";
                continue;
            }

            bool const hasUovKey = mo->hasUovKey();
            // Resolve trust before applyGossipManifest takes the manifest-cache
            // lock: listed() takes the validator-list lock, so ordering it
            // first avoids holding the two locks in opposite orders.
            bool const isTrusted = app_.getValidators().listed(mo->masterKey);

            // Bound untrusted work: process at most maxUntrusted untrusted
            // manifests, but never skip a trusted one. Trusted manifests are
            // not counted against the cap.
            if (!isTrusted)
            {
                if (untrusted >= maxUntrusted)
                {
                    skippedUntrusted = true;
                    continue;
                }
                ++untrusted;
            }

            auto const result = applyGossipManifest(
                app_.getValidatorManifests(),
                app_.getLedgerMaster(),
                std::move(*mo),
                isTrusted ? ManifestRateLimitCapPolicy::Uncapped
                          : ManifestRateLimitCapPolicy::Capped);

            if (result == ManifestDisposition::Invalid)
            {
                // Every node verifies a manifest before relaying it, so a
                // well-behaved peer never sends one that fails here. Charge the
                // sender and stop: the rest of the message is not processed,
                // so one message costs at most one failed check.
                from->charge(resource::kFeeInvalidSignature, "invalid manifest");
                JLOG(journal.debug())
                    << "Manifests: stopped at #" << i + 1 << " of " << total << ": invalid";
                break;
            }

            if (result == ManifestDisposition::Accepted ||
                result == ManifestDisposition::AcceptedProbation ||
                result == ManifestDisposition::UntrustedThrottled)
            {
                // N.B.: this is important; the applyGossipManifest call above moves
                //       the loaded Manifest out of the optional so we need to
                //       reload it here.
                mo = deserializeManifest(s);
                XRPL_ASSERT(
                    mo,
                    "xrpl::OverlayImpl::onManifests : manifest "
                    "deserialization succeeded");
                // NOLINTBEGIN(bugprone-unchecked-optional-access) assert above
                app_.getOPs().pubManifest(*mo);
                // NOLINTEND(bugprone-unchecked-optional-access)

                // Probation entries are held locally until the key validates;
                // a throttled update is relayed by the cache once the key
                // validates after the interval. Neither charges the sender.
                if (result != ManifestDisposition::Accepted)
                {
                    if (result == ManifestDisposition::UntrustedThrottled)
                        ++throttled;
                    continue;
                }

                // A manifest with a uov key is sent to no peer before QuantumUOV.
                if (!hasUovKey || uovEnabled)
                    relay.emplace_back(s);

                // Persist to the wallet DB only for trusted keys, so untrusted
                // gossip never survives a restart.
                if (isTrusted)
                {
                    auto db = app_.getWalletDB().checkoutDb();
                    addValidatorManifest(*db, s);
                }
            }
        }
        else
        {
            JLOG(journal.debug()) << "Malformed manifest #" << i + 1 << ": " << s.size()
                                  << " bytes";
            malformed = true;
            continue;
        }
    }

    if (skippedUntrusted)
    {
        // The sender exceeded the untrusted per-message cap. Charge it (once,
        // here) so a flood of untrusted manifests is penalized.
        from->charge(resource::kFeeMalformedRequest, "too many untrusted manifests");

        JLOG(journal.warn()) << "Manifests: message had " << total
                             << " entries; processed all trusted plus the first " << maxUntrusted
                             << " untrusted";
    }

    if (throttled > 0)
    {
        JLOG(journal.debug()) << "Manifests: " << throttled << " of " << total
                              << " untrusted updates stored with relay deferred";
    }

    // One charge for a message, however many of its entries do not parse.
    if (malformed)
        from->charge(resource::kFeeInvalidData, "malformed manifest");

    for (auto const& message : detail::splitManifests(
             std::move(relay),
             kMaxManifestsMessageBytes,
             maxManifestsMessageEntries(
                 app_.config().maxTrustedCount, app_.config().maxUntrustedCount)))
    {
        forEach([m2 = std::make_shared<Message>(message, protocol::mtMANIFESTS)](
                    std::shared_ptr<PeerImp> const& p) { p->send(m2); });
    }
}

void
OverlayImpl::reportInboundTraffic(TrafficCount::Category cat, std::size_t size)
{
    traffic_.addCount(cat, true, size);
}

void
OverlayImpl::reportInboundBytes(TrafficCount::Category cat, std::size_t bytes)
{
    traffic_.addInboundBytes(cat, bytes);
}

void
OverlayImpl::reportOutboundTraffic(TrafficCount::Category cat, std::size_t size)
{
    traffic_.addCount(cat, false, size);
}
/**
 * The number of active peers on the network
 * Active peers are only those peers that have completed the handshake
 * and are running the XRPL protocol.
 */
std::size_t
OverlayImpl::size() const
{
    std::scoped_lock const lock(mutex_);
    return ids_.size();
}

int
OverlayImpl::limit()
{
    return peerFinder_->config().maxPeers;
}

json::Value
OverlayImpl::getOverlayInfo() const
{
    using namespace std::chrono;
    json::Value jv;
    auto& av = jv[jss::active] = json::Value(json::ValueType::Array);

    forEach([&](std::shared_ptr<PeerImp> const& sp) {
        auto& pv = av.append(json::Value(json::ValueType::Object));
        pv[jss::public_key] = base64Encode(sp->getNodePublic().data(), sp->getNodePublic().size());
        pv[jss::type] = sp->slot()->inbound() ? jss::in : jss::out;
        pv[jss::uptime] = static_cast<std::uint32_t>(duration_cast<seconds>(sp->uptime()).count());
        if (sp->crawl())
        {
            pv[jss::ip] = sp->getRemoteAddress().address().to_string();
            if (sp->slot()->inbound())
            {
                if (auto port = sp->slot()->listeningPort())
                    pv[jss::port] = *port;
            }
            else
            {
                pv[jss::port] = sp->getRemoteAddress().port();
            }
        }

        {
            auto const version{sp->getVersion()};
            if (!version.empty())
            {
                // Could move here if json::value supported moving from strings
                pv[jss::version] = std::string{version};
            }
        }

        std::uint32_t minSeq = 0, maxSeq = 0;
        sp->ledgerRange(minSeq, maxSeq);
        if (minSeq != 0 || maxSeq != 0)
            pv[jss::complete_ledgers] = std::to_string(minSeq) + "-" + std::to_string(maxSeq);
    });

    return jv;
}

json::Value
OverlayImpl::getServerInfo()
{
    bool const humanReadable = false;
    bool const admin = false;
    bool const counters = false;

    json::Value serverInfo = app_.getOPs().getServerInfo(humanReadable, admin, counters);

    // Filter out some information
    serverInfo.removeMember(jss::hostid);
    serverInfo.removeMember(jss::load_factor_fee_escalation);
    serverInfo.removeMember(jss::load_factor_fee_queue);
    serverInfo.removeMember(jss::validation_quorum);

    if (serverInfo.isMember(jss::validated_ledger))
    {
        json::Value& validatedLedger = serverInfo[jss::validated_ledger];

        validatedLedger.removeMember(jss::base_fee);
        validatedLedger.removeMember(jss::reserve_base_xrp);
        validatedLedger.removeMember(jss::reserve_inc_xrp);
    }

    return serverInfo;
}

json::Value
OverlayImpl::getServerCounts()
{
    return getCountsJson(app_, 10);
}

json::Value
OverlayImpl::getUnlInfo()
{
    json::Value validators = app_.getValidators().getJson();

    if (validators.isMember(jss::publisher_lists))
    {
        json::Value& publisherLists = validators[jss::publisher_lists];

        for (auto& publisher : publisherLists)
        {
            publisher.removeMember(jss::list);
        }
    }

    validators.removeMember(jss::signing_keys);
    validators.removeMember(jss::trusted_validator_keys);
    validators.removeMember(jss::validation_quorum);

    json::Value validatorSites = app_.getValidatorSites().getJson();

    if (validatorSites.isMember(jss::validator_sites))
    {
        validators[jss::validator_sites] = std::move(validatorSites[jss::validator_sites]);
    }

    return validators;
}

// Returns information on verified peers.
json::Value
OverlayImpl::json()
{
    json::Value json;
    for (auto const& peer : getActivePeers())
    {
        json.append(peer->json());
    }
    return json;
}

bool
OverlayImpl::processCrawl(HttpRequestType const& req, Handoff& handoff)
{
    if (req.target() != "/crawl" || setup_.crawlOptions == crawl_options::kDisabled)
        return false;

    boost::beast::http::response<JsonBody> msg;
    msg.version(req.version());
    msg.result(boost::beast::http::status::ok);
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Content-Type", "application/json");
    msg.insert("Connection", "close");
    msg.body()["version"] = json::Value(2u);

    if ((setup_.crawlOptions & crawl_options::kOverlay) != 0u)
    {
        msg.body()["overlay"] = getOverlayInfo();
    }
    if ((setup_.crawlOptions & crawl_options::kServerInfo) != 0u)
    {
        msg.body()["server"] = getServerInfo();
    }
    if ((setup_.crawlOptions & crawl_options::kServerCounts) != 0u)
    {
        msg.body()["counts"] = getServerCounts();
    }
    if ((setup_.crawlOptions & crawl_options::kUnl) != 0u)
    {
        msg.body()["unl"] = getUnlInfo();
    }

    msg.prepare_payload();
    handoff.response = std::make_shared<SimpleWriter>(msg);
    return true;
}

bool
OverlayImpl::processValidatorList(HttpRequestType const& req, Handoff& handoff)
{
    // If the target is in the form "/vl/<validator_list_public_key>",
    // return the most recent validator list for that key.
    constexpr std::string_view kPrefix("/vl/");

    if (!req.target().starts_with(kPrefix) || !setup_.vlEnabled)
        return false;

    std::uint32_t version = 1;

    boost::beast::http::response<JsonBody> msg;
    msg.version(req.version());
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Content-Type", "application/json");
    msg.insert("Connection", "close");

    auto const fail = [&msg, &handoff](auto status) {
        msg.result(status);
        msg.insert("Content-Length", "0");

        msg.body() = json::ValueType::Null;

        msg.prepare_payload();
        handoff.response = std::make_shared<SimpleWriter>(msg);
        return true;
    };

    std::string_view key = req.target().substr(kPrefix.size());

    if (auto const slash = key.find('/'); slash != std::string_view::npos)
    {
        auto const verString = key.substr(0, slash);
        if (!boost::conversion::try_lexical_convert(verString, version))
            return fail(boost::beast::http::status::bad_request);
        key = key.substr(slash + 1);
    }

    if (key.empty())
        return fail(boost::beast::http::status::bad_request);

    // find the list
    auto vl = app_.getValidators().getAvailable(key, version);

    if (!vl)
    {
        // 404 not found
        return fail(boost::beast::http::status::not_found);
    }
    if (!*vl)
    {
        return fail(boost::beast::http::status::bad_request);
    }

    msg.result(boost::beast::http::status::ok);

    msg.body() = *vl;

    msg.prepare_payload();
    handoff.response = std::make_shared<SimpleWriter>(msg);
    return true;
}

bool
OverlayImpl::processHealth(HttpRequestType const& req, Handoff& handoff)
{
    if (req.target() != "/health")
        return false;
    boost::beast::http::response<JsonBody> msg;
    msg.version(req.version());
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Content-Type", "application/json");
    msg.insert("Connection", "close");

    auto info = getServerInfo();

    int lastValidatedLedgerAge = -1;
    if (info.isMember(jss::validated_ledger))
        lastValidatedLedgerAge = info[jss::validated_ledger][jss::age].asInt();
    bool amendmentBlocked = false;
    if (info.isMember(jss::amendment_blocked))
        amendmentBlocked = true;
    int const numberPeers = info[jss::peers].asInt();
    std::string const serverState = info[jss::server_state].asString();
    auto const loadFactor =
        info[jss::load_factor_server].asDouble() / info[jss::load_base].asDouble();

    enum class HealthState { Healthy, Warning, Critical };
    auto health = HealthState::Healthy;
    auto const setHealth = [&health](HealthState state) { health = std::max(health, state); };

    msg.body()[jss::info] = json::ValueType::Object;
    if (lastValidatedLedgerAge >= 7 || lastValidatedLedgerAge < 0)
    {
        msg.body()[jss::info][jss::validated_ledger] = lastValidatedLedgerAge;
        if (lastValidatedLedgerAge < 20)
        {
            setHealth(HealthState::Warning);
        }
        else
        {
            setHealth(HealthState::Critical);
        }
    }

    if (amendmentBlocked)
    {
        msg.body()[jss::info][jss::amendment_blocked] = true;
        setHealth(HealthState::Critical);
    }

    if (numberPeers <= 7)
    {
        msg.body()[jss::info][jss::peers] = numberPeers;
        if (numberPeers != 0)
        {
            setHealth(HealthState::Warning);
        }
        else
        {
            setHealth(HealthState::Critical);
        }
    }

    if (!(serverState == "full" || serverState == "validating" || serverState == "proposing"))
    {
        msg.body()[jss::info][jss::server_state] = serverState;
        if (serverState == "syncing" || serverState == "tracking" || serverState == "connected")
        {
            setHealth(HealthState::Warning);
        }
        else
        {
            setHealth(HealthState::Critical);
        }
    }

    if (loadFactor > 100)
    {
        msg.body()[jss::info][jss::load_factor] = loadFactor;
        if (loadFactor < 1000)
        {
            setHealth(HealthState::Warning);
        }
        else
        {
            setHealth(HealthState::Critical);
        }
    }

    switch (health)
    {
        case HealthState::Healthy:
            msg.result(boost::beast::http::status::ok);
            break;
        case HealthState::Warning:
            msg.result(boost::beast::http::status::service_unavailable);
            break;
        case HealthState::Critical:
            msg.result(boost::beast::http::status::internal_server_error);
            break;
    }

    msg.prepare_payload();
    handoff.response = std::make_shared<SimpleWriter>(msg);
    return true;
}

bool
OverlayImpl::processRequest(HttpRequestType const& req, Handoff& handoff)
{
    // Take advantage of || short-circuiting
    return processCrawl(req, handoff) || processValidatorList(req, handoff) ||
        processHealth(req, handoff);
}

Overlay::PeerSequence
OverlayImpl::getActivePeers() const
{
    Overlay::PeerSequence ret;
    ret.reserve(size());

    forEach([&ret](std::shared_ptr<PeerImp> const& sp) { ret.emplace_back(sp); });

    return ret;
}

Overlay::PeerSequence
OverlayImpl::getActivePeers(
    std::set<Peer::ID> const& toSkip,
    std::size_t& active,
    std::size_t& disabled,
    std::size_t& enabledInSkip) const
{
    Overlay::PeerSequence ret;
    std::scoped_lock const lock(mutex_);

    active = ids_.size();
    disabled = enabledInSkip = 0;
    ret.reserve(ids_.size());

    // NOTE The purpose of p is to delay the destruction of PeerImp
    std::shared_ptr<PeerImp> p;
    for (auto& [id, w] : ids_)
    {
        if (p = w.lock(); p != nullptr)
        {
            bool const reduceRelayEnabled = p->txReduceRelayEnabled();
            // tx reduced relay feature disabled
            if (!reduceRelayEnabled)
                ++disabled;

            if (!toSkip.contains(id))
            {
                ret.emplace_back(std::move(p));
            }
            else if (reduceRelayEnabled)
            {
                ++enabledInSkip;
            }
        }
    }

    return ret;
}

void
OverlayImpl::checkTracking(std::uint32_t index)
{
    forEach([index](std::shared_ptr<PeerImp> const& sp) { sp->checkTracking(index); });
}

std::shared_ptr<Peer>
OverlayImpl::findPeerByShortID(Peer::ID const& id) const
{
    std::scoped_lock const lock(mutex_);
    auto const iter = ids_.find(id);
    if (iter != ids_.end())
        return iter->second.lock();
    return {};
}

// A public key hash map was not used due to the peer connect/disconnect
// update overhead outweighing the performance of a small set linear search.
std::shared_ptr<Peer>
OverlayImpl::findPeerByPublicKey(PublicKey const& pubKey)
{
    std::scoped_lock const lock(mutex_);
    // NOTE The purpose of peer is to delay the destruction of PeerImp
    std::shared_ptr<PeerImp> peer;
    for (auto const& e : ids_)
    {
        if (peer = e.second.lock(); peer != nullptr)
        {
            if (peer->getNodePublic() == pubKey)
                return peer;
        }
    }
    return {};
}

void
OverlayImpl::broadcast(protocol::TMProposeSet const& m)
{
    auto const sm = std::make_shared<Message>(m, protocol::mtPROPOSE_LEDGER);
    forEach([&](std::shared_ptr<PeerImp> const& p) { p->send(sm); });
}

std::set<Peer::ID>
OverlayImpl::relay(protocol::TMProposeSet const& m, UInt256 const& uid, PublicKey const& validator)
{
    if (auto const toSkip = app_.getHashRouter().shouldRelay(uid))
    {
        auto const sm = std::make_shared<Message>(m, protocol::mtPROPOSE_LEDGER, validator);
        forEach([&](std::shared_ptr<PeerImp> const& p) {
            if (!toSkip->contains(p->id()))
                p->send(sm);
        });
        return *toSkip;
    }
    return {};
}

void
OverlayImpl::broadcast(protocol::TMValidation const& m)
{
    auto const sm = std::make_shared<Message>(m, protocol::mtVALIDATION);
    forEach([sm](std::shared_ptr<PeerImp> const& p) { p->send(sm); });
}

template <class Work>
void
OverlayImpl::runOnSlotsStrand(Work&& work)
{
    if (!slots_.baseSquelchReady())
        return;

    if (!strand_.running_in_this_thread())
    {
        post(strand_, std::forward<Work>(work));
        return;
    }

    std::forward<Work>(work)();
}

std::function<void()>
OverlayImpl::ignoredSquelchCallback()
{
    return [this] { reportInboundTraffic(TrafficCount::Category::SquelchIgnored, 0); };
}

std::set<Peer::ID>
OverlayImpl::relay(
    protocol::TMValidation const& message,
    UInt256 const& uid,
    PublicKey const& validator,
    bool isTrusted)
{
    // A copy that arrives after the relay reaches the squelch slots by uid
    // alone. So the signer is recorded first. shouldRelay is the only place
    // the relay time is set. The record is made, or posted to the strand,
    // before shouldRelay runs. The strand runs posts in order. So a copy that
    // sees the relay time finds the record in the slots. The exceptions are a
    // record that has aged out and base squelching that became ready after
    // the relay.
    runOnSlotsStrand([this, uid, validator] { slots_.recordSigner(uid, validator); });

    if (auto const toSkip = app_.getHashRouter().shouldRelay(uid))
    {
        auto const category = isTrusted ? TrafficCount::Category::Validation
                                        : TrafficCount::Category::ValidationUntrusted;
        auto const sm =
            std::make_shared<Message>(message, protocol::mtVALIDATION, validator, category);
        forEach([&](std::shared_ptr<PeerImp> const& peer) {
            if (!toSkip->contains(peer->id()))
                peer->send(sm);
        });
        return *toSkip;
    }

    return {};
}

std::vector<std::shared_ptr<Message>>
OverlayImpl::getManifestsMessages()
{
    std::scoped_lock const g(manifestLock_);

    // A manifest with a uov key is sent to no peer before QuantumUOV, so the messages are
    // built again when that state changes.
    bool const uovEnabled = app_.getLedgerMaster().isUovEnabled();
    if (auto seq = app_.getValidatorManifests().sequence();
        seq != manifestListSeq_ || uovEnabled != manifestListUovEnabled_)
    {
        // Phase 1: snapshot the cache under its own lock. Do not call
        // Validators::listed() here — that takes the validator-list lock, and
        // forEachManifest holds the manifest-cache lock, so consulting trust
        // inside the callback would invert the lock order used elsewhere
        // (see onManifests) and risk deadlock. Probation entries are
        // local-only and never sent to peers.
        struct CachedManifest
        {
            PublicKey masterKey;
            std::shared_ptr<std::string const> serialized;
        };
        std::vector<CachedManifest> cached;
        app_.getValidatorManifests().forEachManifest(
            [&cached](std::size_t s) { cached.reserve(s); },
            [&cached, uovEnabled](Manifest const& manifest, std::optional<UntrustedTier> tier) {
                if (tier == UntrustedTier::Probation || (manifest.hasUovKey() && !uovEnabled))
                    return;
                cached.push_back({
                    .masterKey = manifest.masterKey,
                    .serialized = manifest.serialized,
                });
            });

        // Phase 2: no cache lock held, so trust checks are safe. Include every
        // trusted manifest, then fill any remaining headroom up to the
        // configured untrusted count with gossip. Trusted manifests are never
        // dropped; the trusted count only sizes a message.
        std::vector<CachedManifest*> selected;
        std::vector<CachedManifest*> untrusted;
        for (auto& e : cached)
        {
            if (app_.getValidators().listed(e.masterKey))
            {
                selected.push_back(&e);
            }
            else
            {
                untrusted.push_back(&e);
            }
        }

        // Cap untrusted only; trusted manifests are all included above.
        auto const take =
            std::min(untrustedManifestCount(app_.config().maxUntrustedCount), untrusted.size());
        selected.insert(selected.end(), untrusted.begin(), untrusted.begin() + take);

        // Shuffle the order. Cryptographic randomness is not needed here.
        std::shuffle(selected.begin(), selected.end(), defaultPrng());

        std::vector<std::string> manifests;
        auto& hr = app_.getHashRouter();
        manifests.reserve(selected.size());
        for (auto* e : selected)
        {
            hr.addSuppression(manifestHash(makeSlice(*e->serialized)));
            manifests.push_back(*e->serialized);
        }

        manifestMessages_.clear();
        for (auto const& tm : detail::splitManifests(
                 std::move(manifests),
                 kMaxManifestsMessageBytes,
                 maxManifestsMessageEntries(
                     app_.config().maxTrustedCount, app_.config().maxUntrustedCount)))
            manifestMessages_.push_back(std::make_shared<Message>(tm, protocol::mtMANIFESTS));

        manifestListSeq_ = seq;
        manifestListUovEnabled_ = uovEnabled;
    }

    return manifestMessages_;
}

void
OverlayImpl::relay(
    UInt256 const& hash,
    protocol::TMTransaction const& tx,
    std::set<Peer::ID> const& toSkip)
{
    try
    {
        SerialIter sit(makeSlice(tx.rawtransaction()));

        // Pseudo-transactions are neither relayed nor queued for reduce-relay.
        if (isPseudoTx(STTx{sit}))
        {
            JLOG(journal_.debug()) << "Pseudo-transactions must not be relayed: " << hash;
            return;
        }
    }
    catch (std::exception const&)
    {
        // Could not construct STTx, not relaying
        JLOG(journal_.debug()) << "Could not construct STTx: " << hash;
        return;
    }

    relayChecked(hash, tx, toSkip);
}

void
OverlayImpl::relay(
    STTx const& tx,
    protocol::TMTransaction const& m,
    std::set<Peer::ID> const& toSkip)
{
    if (isPseudoTx(tx))
        return;

    relayChecked(tx.getTransactionID(), m, toSkip);
}

void
OverlayImpl::relayChecked(
    UInt256 const& hash,
    protocol::TMTransaction const& tx,
    std::set<Peer::ID> const& toSkip)
{
    Overlay::PeerSequence peers = {};
    std::size_t total = 0;
    std::size_t disabled = 0;
    std::size_t enabledInSkip = 0;

    auto const sm = std::make_shared<Message>(tx, protocol::mtTRANSACTION);
    peers = getActivePeers(toSkip, total, disabled, enabledInSkip);
    auto const minRelay = app_.config().txReduceRelayMinPeers + disabled;

    if (!app_.config().txReduceRelayEnable || total <= minRelay)
    {
        for (auto const& p : peers)
            p->send(sm);
        if (app_.config().txReduceRelayEnable || app_.config().txReduceRelayMetrics)
            txMetrics_.addMetrics(total, toSkip.size(), 0);
        return;
    }

    // We have more peers than the minimum (disabled + minimum enabled),
    // relay to all disabled and some randomly selected enabled that
    // do not have the transaction.
    auto const enabledTarget = app_.config().txReduceRelayMinPeers +
        ((total - minRelay) * app_.config().txRelayPercentage / 100);

    txMetrics_.addMetrics(enabledTarget, toSkip.size(), disabled);

    if (enabledTarget > enabledInSkip)
        std::shuffle(peers.begin(), peers.end(), defaultPrng());

    JLOG(journal_.trace()) << "relaying tx, total peers " << peers.size() << " selected "
                           << enabledTarget << " skip " << toSkip.size() << " disabled "
                           << disabled;

    // count skipped peers with the enabled feature towards the quota
    std::uint16_t enabledAndRelayed = enabledInSkip;
    for (auto const& p : peers)
    {
        // always relay to a peer with the disabled feature
        if (!p->txReduceRelayEnabled())
        {
            p->send(sm);
        }
        else if (enabledAndRelayed < enabledTarget)
        {
            enabledAndRelayed++;
            p->send(sm);
        }
        else
        {
            p->addTxQueue(hash);
        }
    }
}

//------------------------------------------------------------------------------

void
OverlayImpl::remove(Child& child)
{
    std::scoped_lock const lock(mutex_);
    list_.erase(&child);
    if (list_.empty())
        cond_.notify_all();
}

void
OverlayImpl::stopChildren()
{
    // Calling list_[].second->stop() may cause list_ to be modified
    // (OverlayImpl::remove() may be called on this same thread).  So
    // iterating directly over list_ to call child->stop() could lead to
    // undefined behavior.
    //
    // Therefore we copy all of the weak/shared ptrs out of list_ before we
    // start calling stop() on them.  That guarantees OverlayImpl::remove()
    // won't be called until vector<> children leaves scope.
    std::vector<std::shared_ptr<Child>> children;
    {
        std::scoped_lock const lock(mutex_);
        if (!work_)
            return;
        work_ = std::nullopt;

        children.reserve(list_.size());
        for (auto const& element : list_)
        {
            children.emplace_back(element.second.lock());
        }
    }  // lock released

    for (auto const& child : children)
    {
        if (child != nullptr)
            child->stop();
    }
}

void
OverlayImpl::autoConnect()
{
    auto const result = peerFinder_->autoconnect();
    for (auto const& addr : result)
        connect(addr);
}

void
OverlayImpl::sendEndpoints()
{
    auto const result = peerFinder_->buildEndpointsForPeers();
    for (auto const& e : result)
    {
        std::shared_ptr<PeerImp> peer;
        bool activated{};
        {
            std::scoped_lock const lock(mutex_);
            auto const iter = peers_.find(e.first);
            if (iter != peers_.end())
                peer = iter->second.lock();

            // Only an activated peer (in ids_) is sent endpoints: an inbound one may still be
            // writing its handshake response, and a send would start a second write on the stream.
            activated = peer && ids_.contains(peer->id());
        }
        if (activated)
            peer->sendEndpoints(e.second.begin(), e.second.end());
    }
}

void
OverlayImpl::sendTxQueue() const
{
    forEach([](auto const& p) {
        if (p->txReduceRelayEnabled())
            p->sendTxQueue();
    });
}

std::shared_ptr<Message>
makeSquelchMessage(PublicKey const& validator, bool squelch, std::chrono::seconds squelchDuration)
{
    protocol::TMSquelch m;
    m.set_squelch(squelch);
    m.set_validatorpubkey(validator.data(), validator.size());
    if (squelch)
        m.set_squelchduration(squelchDuration.count());
    return std::make_shared<Message>(m, protocol::mtSQUELCH);
}

bool
OverlayImpl::maySquelch(PublicKey const& validator) const
{
    return !uov::isValidatorReference(validator.slice()) || app_.getLedgerMaster().isUovEnabled();
}

void
OverlayImpl::unsquelch(PublicKey const& validator, Peer::ID id) const
{
    if (!maySquelch(validator))
        return;

    if (auto const peer = findPeerByShortID(id); peer)
    {
        // optimize - multiple message with different
        // validator might be sent to the same peer
        peer->send(makeSquelchMessage(validator, false, std::chrono::seconds{0}));
    }
}

void
OverlayImpl::squelch(PublicKey const& validator, Peer::ID id, std::chrono::seconds squelchDuration)
    const
{
    if (!maySquelch(validator))
        return;

    if (auto const peer = findPeerByShortID(id); peer)
    {
        peer->send(makeSquelchMessage(validator, true, squelchDuration));
    }
}

void
OverlayImpl::updateSlotAndSquelch(
    UInt256 const& key,
    PublicKey const& validator,
    std::set<Peer::ID>&& peers,
    protocol::MessageType type)
{
    runOnSlotsStrand([this, key, validator, peers = std::move(peers), type] {
        for (auto const id : peers)
            slots_.updateSlotAndSquelch(key, validator, id, type, ignoredSquelchCallback());
    });
}

void
OverlayImpl::updateSlotAndSquelch(
    UInt256 const& key,
    PublicKey const& validator,
    Peer::ID peer,
    protocol::MessageType type)
{
    runOnSlotsStrand([this, key, validator, peer, type] {
        slots_.updateSlotAndSquelch(key, validator, peer, type, ignoredSquelchCallback());
    });
}

void
OverlayImpl::updateSlotAndSquelch(UInt256 const& key, Peer::ID peer, protocol::MessageType type)
{
    runOnSlotsStrand([this, key, peer, type] {
        slots_.updateSlotAndSquelch(key, peer, type, ignoredSquelchCallback());
    });
}

void
OverlayImpl::deletePeer(Peer::ID id)
{
    // Always a posted task, even when already on the strand: the caller is the
    // peer's destructor, which can run inside a slot handler on this strand,
    // and the slots must not change while they are being iterated. Peer ids are
    // never reused, so the entry is harmless until the task runs.
    post(strand_, [this, id] { slots_.deletePeer(id, true); });
}

void
OverlayImpl::deleteIdlePeers()
{
    if (!strand_.running_in_this_thread())
    {
        post(strand_, [this] { deleteIdlePeers(); });
        return;
    }

    slots_.deleteIdlePeers();
}

//------------------------------------------------------------------------------

Overlay::Setup
setupOverlay(BasicConfig const& config, beast::Journal j)
{
    Overlay::Setup setup;

    {
        auto const& section = config.section(Sections::kOverlay);
        setup.context = makeSslContext("");

        set(setup.ipLimit, "ip_limit", section);
        if (setup.ipLimit < 0)
            Throw<std::runtime_error>("Configured IP limit is invalid");

        std::string ip;
        set(ip, "public_ip", section);
        if (!ip.empty())
        {
            boost::system::error_code ec;
            setup.publicIp = boost::asio::ip::make_address(ip, ec);
            if (ec || !beast::ip::isPublic(setup.publicIp))
                Throw<std::runtime_error>("Configured public IP is invalid");
        }

        set(setup.verifyEndpoints, true, "verify_endpoints", section);
        if (!setup.verifyEndpoints)
        {
            JLOG(j.warn()) << "Endpoint verification is disabled. This is a "
                              "security risk and should only be used for "
                              "testing.";
        }
    }

    {
        auto const& section = config.section(Sections::kCrawl);
        auto const& values = section.values();

        if (values.size() > 1)
        {
            Throw<std::runtime_error>("Configured [crawl] section is invalid, too many values");
        }

        bool crawlEnabled = true;

        // Only allow "0|1" as a value
        if (values.size() == 1)
        {
            try
            {
                crawlEnabled = boost::lexical_cast<bool>(values.front());
            }
            catch (boost::bad_lexical_cast const&)
            {
                Throw<std::runtime_error>(std::format(
                    "Configured [crawl] section has invalid value: {}", values.front()));
            }
        }

        if (crawlEnabled)
        {
            if (get<bool>(section, Keys::kOverlay, true))
            {
                setup.crawlOptions |= crawl_options::kOverlay;
            }
            if (get<bool>(section, Keys::kServer, true))
            {
                setup.crawlOptions |= crawl_options::kServerInfo;
            }
            if (get<bool>(section, Keys::kCounts, false))
            {
                setup.crawlOptions |= crawl_options::kServerCounts;
            }
            if (get<bool>(section, Keys::kUnl, true))
            {
                setup.crawlOptions |= crawl_options::kUnl;
            }
        }
    }
    {
        auto const& section = config.section(Sections::kVl);

        set(setup.vlEnabled, "enabled", section);
    }

    try
    {
        auto id = config.legacy(Sections::kNetworkId);

        if (!id.empty())
        {
            if (id == "main")
                id = "0";

            if (id == "testnet")
                id = "1";

            if (id == "devnet")
                id = "2";

            setup.networkID = beast::lexicalCastThrow<std::uint32_t>(id);
        }
    }
    catch (...)
    {
        Throw<std::runtime_error>(
            "Configured [network_id] section is invalid: must be a number "
            "or one of the strings 'main', 'testnet' or 'devnet'.");
    }

    return setup;
}

std::unique_ptr<Overlay>
makeOverlay(
    Application& app,
    Overlay::Setup const& setup,
    ServerHandler& serverHandler,
    resource::Manager& resourceManager,
    Resolver& resolver,
    boost::asio::io_context& ioContext,
    BasicConfig const& config,
    beast::insight::Collector::Ptr const& collector)
{
    return std::make_unique<OverlayImpl>(
        app, setup, serverHandler, resourceManager, resolver, ioContext, config, collector);
}

}  // namespace xrpl
