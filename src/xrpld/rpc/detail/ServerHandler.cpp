#include <xrpld/rpc/ServerHandler.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/rpc/RPCHandler.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/Handler.h>
#include <xrpld/rpc/detail/Tuning.h>
#include <xrpld/rpc/detail/WSInfoSub.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/make_SSLContext.h>
#include <xrpl/beast/net/IPAddress.h>
#include <xrpl/beast/net/IPAddressConversion.h>
#include <xrpl/beast/rfc2616.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/server/Port.h>
#include <xrpl/server/Server.h>
#include <xrpl/server/Session.h>
#include <xrpl/server/SimpleWriter.h>
#include <xrpl/server/WSSession.h>
#include <xrpl/server/detail/JSONRPCUtil.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_prefix.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/multi_buffer.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/websocket/impl/rfc6455.hpp>
#include <boost/beast/websocket/rfc6455.hpp>
#include <boost/locale/utf.hpp>
#include <boost/system/detail/error_code.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl {

class Peer;
class LedgerMaster;
class Transaction;
class ValidatorKeys;
class CanonicalTXSet;

/**
 * Tells if a request is a status request.
 *
 * @param request The request.
 * @return True for a GET of `/` with an empty body and HTTP 1.1 or later.
 */
static bool
isStatusRequest(HttpRequestType const& request)
{
    return request.version() >= 11 && request.target() == "/" && request.body().size() == 0 &&
        request.method() == boost::beast::http::verb::get;
}

/**
 * Builds a response with the body `Invalid protocol.` and the header
 * `Connection: close`.
 *
 * @param request The request. It gives the HTTP version of the response.
 * @param status The status of the response.
 * @return A handoff that holds the response.
 */
static Handoff
statusRequestResponse(HttpRequestType const& request, boost::beast::http::status status)
{
    using namespace boost::beast::http;
    Handoff handoff;
    response<string_body> msg;
    msg.version(request.version());
    msg.result(status);
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Content-Type", "text/html");
    msg.insert("Connection", "close");
    msg.body() = "Invalid protocol.";
    msg.prepare_payload();
    handoff.response = std::make_shared<SimpleWriter>(msg);
    return handoff;
}

// VFALCO TODO Rewrite to use boost::beast::http::fields
/**
 * Checks the HTTP basic authentication of a request against a port.
 *
 * @param port The port. It gives the user and the password.
 * @param h The headers of the request, with the names in lower case.
 * @return True when the port has no user or no password, or when the
 *         `authorization` header is `Basic` with the user and the password of
 *         the port. False otherwise.
 */
static bool
authorized(Port const& port, std::map<std::string, std::string> const& h)
{
    if (port.user.empty() || port.password.empty())
        return true;

    auto const it = h.find("authorization");
    if ((it == h.end()) || (!it->second.starts_with("Basic ")))
        return false;
    std::string strUserPass64 = it->second.substr(6);
    strUserPass64 = trimWhitespace(strUserPass64);
    std::string const strUserPass = base64Decode(strUserPass64);
    std::string::size_type const nColon = strUserPass.find(':');
    if (nColon == std::string::npos)
        return false;
    std::string const strUser = strUserPass.substr(0, nColon);
    std::string const strPassword = strUserPass.substr(nColon + 1);
    return strUser == port.user && strPassword == port.password;
}

ServerHandler::ServerHandler(
    ServerHandlerCreator const&,
    Application& app,
    boost::asio::io_context& ioContext,
    JobQueue& jobQueue,
    NetworkOPs& networkOPs,
    resource::Manager& resourceManager,
    CollectorManager& cm)
    : app_(app)
    , resourceManager_(resourceManager)
    , journal_(app_.getJournal("Server"))
    , networkOPs_(networkOPs)
    , server_(makeServer(*this, ioContext, app_.getJournal("Server")))
    , jobQueue_(jobQueue)
{
    auto const& group(cm.group("rpc"));
    rpcRequests_ = group->makeCounter("requests");
    rpcSize_ = group->makeEvent("size");
    rpcTime_ = group->makeEvent("time");
}

ServerHandler::~ServerHandler()
{
    server_ = nullptr;
}

void
ServerHandler::setup(Setup const& setup, beast::Journal journal)
{
    setup_ = setup;
    endpoints_ = server_->ports(setup.ports);

    // fix auto ports
    for (auto& port : setup_.ports)
    {
        if (auto const it = endpoints_.find(port.name); it != endpoints_.end())
        {
            auto const endpointPort = it->second.port();
            if (port.port == 0u)
                port.port = endpointPort;

            if ((setup_.client.port == 0u) &&
                (port.protocol.contains("http") || port.protocol.contains("https")))
                setup_.client.port = endpointPort;

            if ((setup_.overlay.port() == 0u) && port.protocol.contains("peer"))
                setup_.overlay.port(endpointPort);
        }
    }
}

//------------------------------------------------------------------------------

void
ServerHandler::stop()
{
    server_->close();
    {
        std::unique_lock lock(mutex_);
        condition_.wait(lock, [this] { return stopped_; });
    }
}

//------------------------------------------------------------------------------

std::size_t
ServerHandler::maxRequestSize()
{
    return rpc::tuning::kMaxRequestSize;
}

bool
ServerHandler::onAccept(Session& session, boost::asio::ip::tcp::endpoint endpoint)
{
    auto const& port = session.port();

    auto const c = [this, &port] {
        std::scoped_lock const lock(mutex_);
        return ++count_[port];
    }();

    if ((port.limit != 0) && c >= port.limit)
    {
        JLOG(journal_.trace()) << port.name << " is full; dropping " << endpoint;
        return false;
    }

    return true;
}

Handoff
ServerHandler::onHandoff(
    Session& session,
    std::unique_ptr<StreamType>&& bundle,
    HttpRequestType&& request,
    boost::asio::ip::tcp::endpoint const& remoteAddress)
{
    using namespace boost::beast;
    auto const& p{session.port().protocol};
    bool const isWs{
        p.contains("ws") || p.contains("ws2") || p.contains("wss") || p.contains("wss2"),
    };

    if (websocket::is_upgrade(request))
    {
        if (!isWs)
            return statusRequestResponse(request, http::status::unauthorized);

        std::shared_ptr<WSSession> ws;
        try
        {
            ws = session.websocketUpgrade();
        }
        catch (std::exception const& e)
        {
            JLOG(journal_.error()) << "Exception upgrading websocket: " << e.what() << "\n";
            return statusRequestResponse(request, http::status::internal_server_error);
        }

        auto is{std::make_shared<WSInfoSub>(networkOPs_, ws)};
        auto const beastRemoteAddress = beast::IPAddressConversion::fromAsio(remoteAddress);
        is->getConsumer() = requestInboundEndpoint(
            resourceManager_,
            beastRemoteAddress,
            requestRole(Role::GUEST, session.port(), json::Value(), beastRemoteAddress, is->user()),
            is->user(),
            is->forwardedFor());
        ws->appDefined = std::move(is);
        ws->run();

        Handoff handoff;
        handoff.moved = true;
        return handoff;
    }

    if (bundle && p.contains("peer"))
        return app_.getOverlay().onHandoff(std::move(bundle), std::move(request), remoteAddress);

    if (isWs && isStatusRequest(request))
        return statusResponse(request);

    // Otherwise pass to legacy onRequest or websocket
    return {};
}

/**
 * Makes the output function of a session.
 *
 * @param session The session. The function keeps a reference to it.
 * @return A function that writes its text to the session.
 */
static inline json::Output
makeOutput(Session& session)
{
    return [&](std::string_view b) { session.write(b.data(), b.size()); };
}

/**
 * Copies HTTP header fields into a map.
 *
 * @param h The header fields.
 * @return The value of each field by its name in lower case. When a name occurs
 *         more than one time, the last value stays.
 */
static std::map<std::string, std::string>
buildMap(boost::beast::http::fields const& h)
{
    std::map<std::string, std::string> c;
    for (auto const& e : h)
    {
        // key cannot be a std::string_view because it needs to be used in
        // map and along with iterators
        std::string key(e.name_string());
        std::ranges::transform(
            key, key.begin(), [](auto kc) { return std::tolower(static_cast<unsigned char>(kc)); });
        c[key] = e.value();
    }
    return c;
}

/**
 * Returns the leading bytes of a buffer sequence, cut on a character boundary.
 *
 * Cutting at a byte offset can land in the middle of a multi-byte UTF-8
 * character, so the cut is moved back to the start of that character. A sequence
 * short enough to copy whole is returned untouched.
 *
 * @param bs Buffer sequence to copy from.
 * @param nMaxBytes Most bytes to copy; a shorter sequence is copied whole.
 * @return The copied prefix, never longer than nMaxBytes, and valid UTF-8 when
 * the sequence held valid UTF-8.
 */
template <class ConstBufferSequence>
static std::string
buffersToStringPrefix(ConstBufferSequence const& bs, std::size_t nMaxBytes)
{
    // Copy one byte past the limit: it shows whether the cut splits a character.
    auto prefix = boost::beast::buffers_to_string(boost::beast::buffers_prefix(nMaxBytes + 1, bs));
    if (prefix.size() <= nMaxBytes)
        return prefix;

    // A continuation byte right after the cut means the cut is inside a character,
    // so move the cut back to where that character starts.
    auto nCut = nMaxBytes;
    while (nCut > 0 && boost::locale::utf::utf_traits<char>::is_trail(prefix[nCut]))
        --nCut;
    prefix.resize(nCut);
    return prefix;
}

void
ServerHandler::onRequest(Session& session)
{
    // Make sure RPC is enabled on the port
    if (!session.port().protocol.contains("http") && !session.port().protocol.contains("https"))
    {
        httpReply(403, "Forbidden", makeOutput(session), app_.getJournal("RPC"));
        session.close(true);
        return;
    }

    // Check user/password authorization
    if (!authorized(session.port(), buildMap(session.request())))
    {
        httpReply(403, "Forbidden", makeOutput(session), app_.getJournal("RPC"));
        session.close(true);
        return;
    }

    std::shared_ptr<Session> const detachedSession = session.detach();
    auto const postResult = jobQueue_.postCoro(
        JtClientRpc, "RPC-Client", [this, detachedSession](std::shared_ptr<JobQueue::Coro> coro) {
            processSession(detachedSession, coro);
        });
    if (postResult == nullptr)
    {
        // The coroutine was rejected, probably because we're shutting down.
        httpReply(503, "Service Unavailable", makeOutput(*detachedSession), app_.getJournal("RPC"));
        detachedSession->close(true);
        return;
    }
}

void
ServerHandler::onWSMessage(
    std::shared_ptr<WSSession> session,
    std::vector<boost::asio::const_buffer> const& buffers)
{
    json::Value jv;
    if (!json::Reader{}.parse(jv, buffers) || !jv.isObject())
    {
        json::Value jvResult(json::ValueType::Object);
        jvResult[jss::type] = jss::error;
        jvResult[jss::error] = "jsonInvalid";
        jvResult[jss::value] = buffersToStringPrefix(buffers, rpc::tuning::kMaxEchoedRequestSize);
        boost::beast::multi_buffer sb;
        json::stream(jvResult, [&sb](auto const p, auto const n) {
            sb.commit(boost::asio::buffer_copy(sb.prepare(n), boost::asio::buffer(p, n)));
        });
        JLOG(journal_.trace()) << "Websocket sending '" << jvResult << "'";
        session->send(std::make_shared<StreambufWSMsg<decltype(sb)>>(std::move(sb)));

        // Send first, then charge: close() lets a queued reply drain, so the
        // sender still receives this error even when the charge drops it.
        auto const is = std::static_pointer_cast<WSInfoSub>(session->appDefined);
        is->getConsumer().charge(resource::kFeeMalformedRpc);
        if (is->getConsumer().disconnect(journal_))
        {
            session->close({boost::beast::websocket::policy_error, "threshold exceeded"});
            return;
        }

        session->complete();
        return;
    }

    JLOG(journal_.trace()) << "Websocket received '" << jv << "'";

    auto const postResult = jobQueue_.postCoro(
        JtClientWebsocket,
        "WS-Client",
        [this, session, jv = std::move(jv)](std::shared_ptr<JobQueue::Coro> const& coro) {
            auto const jr = this->processSession(session, coro, jv);
            auto const s = to_string(jr);
            auto const n = s.length();
            boost::beast::multi_buffer sb(n);
            sb.commit(boost::asio::buffer_copy(sb.prepare(n), boost::asio::buffer(s.c_str(), n)));
            session->send(std::make_shared<StreambufWSMsg<decltype(sb)>>(std::move(sb)));
            session->complete();
        });
    if (postResult == nullptr)
    {
        // The coroutine was rejected, probably because we're shutting down.
        session->close({boost::beast::websocket::going_away, "Shutting Down"});
    }
}

void
ServerHandler::onClose(Session& session, boost::system::error_code const&)
{
    std::scoped_lock const lock(mutex_);
    --count_[session.port()];
}

void
ServerHandler::onStopped(Server&)
{
    std::scoped_lock const lock(mutex_);
    stopped_ = true;
    condition_.notify_one();
}

//------------------------------------------------------------------------------

/**
 * Logs the time that a request took. The severity is `error` from 10 seconds,
 * `warning` from 1 second and `debug` below that.
 *
 * @tparam T The duration type.
 * @param request The request, which the message includes.
 * @param duration The time that the request took.
 * @param journal The journal to write to.
 *
 * @note The function has external linkage, although only this file uses it.
 */
template <class T>
void
logDuration(json::Value const& request, T const& duration, beast::Journal& journal)
{
    using namespace std::chrono_literals;
    auto const level = [&] {
        if (duration >= 10s)
            return journal.error();
        if (duration >= 1s)
            return journal.warn();
        return journal.debug();
    }();

    JLOG(level) << "RPC request processing duration = "
                << std::chrono::duration_cast<std::chrono::microseconds>(duration).count()
                << " microseconds. request = " << request;
}

json::Value
ServerHandler::processSession(
    std::shared_ptr<WSSession> const& session,
    std::shared_ptr<JobQueue::Coro> const& coro,
    json::Value const& jv)
{
    auto const is = std::static_pointer_cast<WSInfoSub>(session->appDefined);
    if (is->getConsumer().disconnect(journal_))
    {
        session->close({boost::beast::websocket::policy_error, "threshold exceeded"});
        // FIX: This rpcError is not delivered since the session
        // was just closed.
        return rpcError(RpcSlowDown);
    }

    // Requests without "command" are invalid.
    json::Value jr(json::ValueType::Object);
    resource::Charge loadType = resource::kFeeReferenceRpc;
    try
    {
        auto const apiVersion = rpc::getAPIVersionNumber(jv, app_.config().betaRpcApi);
        if (apiVersion == rpc::kApiInvalidVersion ||
            (!jv.isMember(jss::command) && !jv.isMember(jss::method)) ||
            (jv.isMember(jss::command) && !jv[jss::command].isString()) ||
            (jv.isMember(jss::method) && !jv[jss::method].isString()) ||
            (jv.isMember(jss::command) && jv.isMember(jss::method) &&
             jv[jss::command].asString() != jv[jss::method].asString()))
        {
            jr[jss::type] = jss::response;
            jr[jss::status] = jss::error;
            jr[jss::error] = apiVersion == rpc::kApiInvalidVersion ? jss::invalid_API_version
                                                                   : jss::missingCommand;
            jr[jss::request] = jv;
            if (jv.isMember(jss::id))
                jr[jss::id] = jv[jss::id];
            if (jv.isMember(jss::jsonrpc))
                jr[jss::jsonrpc] = jv[jss::jsonrpc];
            if (jv.isMember(jss::ripplerpc))
                jr[jss::ripplerpc] = jv[jss::ripplerpc];
            if (jv.isMember(jss::api_version))
                jr[jss::api_version] = jv[jss::api_version];

            is->getConsumer().charge(resource::kFeeMalformedRpc);
            return jr;
        }

        auto const required = rpc::roleRequired(
            apiVersion,
            app_.config().betaRpcApi,
            jv.isMember(jss::command) ? jv[jss::command].asString() : jv[jss::method].asString());
        auto const role = requestRole(
            required,
            session->port(),
            jv,
            beast::ip::fromAsio(session->remoteEndpoint().address()),
            is->user());
        if (Role::FORBID == role)
        {
            loadType = resource::kFeeMalformedRpc;
            jr[jss::result] = rpcError(RpcForbidden);
        }
        else
        {
            rpc::JsonContext context{
                {
                    .j = app_.getJournal("RPCHandler"),
                    .app = app_,
                    .loadType = loadType,
                    .netOps = app_.getOPs(),
                    .ledgerMaster = app_.getLedgerMaster(),
                    .consumer = is->getConsumer(),
                    .role = role,
                    .coro = coro,
                    .infoSub = is,
                    .apiVersion = apiVersion,
                },
                jv,
                {.user = is->user(), .forwardedFor = is->forwardedFor()},
            };

            auto const start = std::chrono::system_clock::now();
            rpc::doCommand(context, jr[jss::result]);
            auto const end = std::chrono::system_clock::now();
            logDuration(jv, end - start, journal_);
        }
    }
    catch (std::exception const& ex)
    {
        // LCOV_EXCL_START
        jr[jss::result] = rpc::makeError(RpcInternal);
        JLOG(journal_.error()) << "Exception while processing WS: " << ex.what() << "\n"
                               << "Input JSON: " << json::Compact{json::Value{jv}};
        // LCOV_EXCL_STOP
    }

    is->getConsumer().charge(loadType);
    if (is->getConsumer().warn())
        jr[jss::warning] = jss::load;

    // Currently we will simply unwrap errors returned by the RPC
    // API, in the future maybe we can make the responses
    // consistent.
    //
    // Regularize result. This is duplicate code.
    if (jr[jss::result].isMember(jss::error))
    {
        jr = jr[jss::result];
        jr[jss::status] = jss::error;

        auto rq = jv;

        if (rq.isObject())
        {
            if (rq.isMember(jss::passphrase.cStr()))
                rq[jss::passphrase.cStr()] = "<masked>";
            if (rq.isMember(jss::secret.cStr()))
                rq[jss::secret.cStr()] = "<masked>";
            if (rq.isMember(jss::seed.cStr()))
                rq[jss::seed.cStr()] = "<masked>";
            if (rq.isMember(jss::seed_hex.cStr()))
                rq[jss::seed_hex.cStr()] = "<masked>";
        }

        jr[jss::request] = rq;
    }
    else
    {
        jr[jss::status] = jss::success;
    }

    if (jv.isMember(jss::id))
        jr[jss::id] = jv[jss::id];
    if (jv.isMember(jss::jsonrpc))
        jr[jss::jsonrpc] = jv[jss::jsonrpc];
    if (jv.isMember(jss::ripplerpc))
        jr[jss::ripplerpc] = jv[jss::ripplerpc];
    if (jv.isMember(jss::api_version))
        jr[jss::api_version] = jv[jss::api_version];

    jr[jss::type] = jss::response;
    return jr;
}

// Run as a coroutine.
void
ServerHandler::processSession(
    std::shared_ptr<Session> const& session,
    std::shared_ptr<JobQueue::Coro> coro)
{
    processRequest(
        session->port(),
        boost::beast::buffers_to_string(session->request().body().data()),
        session->remoteAddress().atPort(0),
        makeOutput(*session),
        coro,
        forwardedFor(session->request()),
        [&] -> std::string_view {
            auto const iter = session->request().find("X-User");
            if (iter != session->request().end())
                return iter->value();
            return {};
        }());

    if (beast::rfc2616::isKeepAlive(session->request()))
    {
        session->complete();
    }
    else
    {
        session->close(true);
    }
}

/**
 * Builds the error object of a JSON-RPC rejection.
 *
 * @param code The JSON-RPC error code.
 * @param message The reason of the rejection.
 * @return An object with one member `error`, which has `code` and `message`.
 */
static json::Value
makeJsonError(json::Int code, json::Value&& message)
{
    json::Value sub{json::ValueType::Object};
    sub["code"] = code;
    sub["message"] = std::move(message);
    json::Value r{json::ValueType::Object};
    r["error"] = sub;
    return r;
}

constexpr json::Int kMethodNotFound = -32601;
constexpr json::Int kServerOverloaded = -32604;
constexpr json::Int kForbidden = -32605;
constexpr json::Int kWrongVersion = -32606;

void
ServerHandler::processRequest(
    Port const& port,
    std::string const& request,
    beast::ip::Endpoint const& remoteIPAddress,
    Output const& output,
    std::shared_ptr<JobQueue::Coro> coro,
    std::string_view forwardedFor,
    std::string_view user)
{
    auto const rpcJ = app_.getJournal("RPC");

    // The parameter object passed to requestRole for a request that has none.
    static json::Value const kNoParams(json::ValueType::Object);

    // Charges kFeeMalformedRpc for a request rejected before its method is read.
    // The consumer charged is the one for the role that the port, the remote address and
    // `params` give. Returns that consumer.
    // Doesn't call disconnect(), since each call over the drop threshold charges kFeeDrop.
    // A caller calls it only when a drop would stop further work, as in a batch.
    auto const chargeMalformed = [&](json::Value const& params) {
        resource::Consumer usage = requestInboundEndpoint(
            resourceManager_,
            remoteIPAddress,
            requestRole(Role::GUEST, port, params, remoteIPAddress, user),
            user,
            forwardedFor);
        usage.charge(resource::kFeeMalformedRpc);
        return usage;
    };

    json::Value jsonOrig;
    {
        json::Reader reader;
        if ((request.size() > rpc::tuning::kMaxRequestSize) || !reader.parse(request, jsonOrig) ||
            !jsonOrig || !jsonOrig.isObject())
        {
            chargeMalformed(kNoParams);
            httpReply(
                400,
                "Unable to parse request: " + reader.getFormattedErrorMessages(),
                output,
                rpcJ);
            return;
        }
    }

    bool batch = false;
    unsigned size = 1;
    if (jsonOrig.isMember(jss::method) && jsonOrig[jss::method] == "batch")
    {
        batch = true;
        if (!jsonOrig.isMember(jss::params) || !jsonOrig[jss::params].isArray())
        {
            chargeMalformed(kNoParams);
            httpReply(400, "Malformed batch request", output, rpcJ);
            return;
        }
        size = jsonOrig[jss::params].size();
        if (size > rpc::tuning::kMaxBatchEntries)
        {
            chargeMalformed(kNoParams);
            httpReply(400, "Batch has too many entries", output, rpcJ);
            return;
        }
    }

    json::Value reply(batch ? json::ValueType::Array : json::ValueType::Object);
    auto const start(std::chrono::high_resolution_clock::now());

    for (unsigned i = 0; i < size; ++i)
    {
        json::Value const& jsonRPC = batch ? jsonOrig[jss::params][i] : jsonOrig;

        if (!jsonRPC.isObject())
        {
            bool const dropped = chargeMalformed(kNoParams).disconnect(journal_);
            json::Value r(json::ValueType::Object);
            r[jss::request] = jsonRPC;
            r[jss::error] = makeJsonError(kMethodNotFound, "Method not found");
            reply.append(r);
            if (dropped)
            {
                break;
            }
            continue;
        }

        // The parameter object requestRole reads credentials from, or kNoParams if there is none.
        json::Value const& credentials = jsonRPC.isMember(jss::params) &&
                jsonRPC[jss::params].isArray() && jsonRPC[jss::params].size() > 0 &&
                jsonRPC[jss::params][json::UInt(0)].isObjectOrNull()
            ? jsonRPC[jss::params][json::UInt(0)]
            : kNoParams;

        unsigned apiVersion = rpc::kApiVersionIfUnspecified;
        if (jsonRPC.isMember(jss::params) && jsonRPC[jss::params].isArray() &&
            jsonRPC[jss::params].size() > 0 && jsonRPC[jss::params][0u].isObject())
        {
            apiVersion = rpc::getAPIVersionNumber(
                jsonRPC[jss::params][json::UInt(0)], app_.config().betaRpcApi);
        }

        if (apiVersion == rpc::kApiVersionIfUnspecified && batch)
        {
            // for batch request, api_version may be at a different level
            apiVersion = rpc::getAPIVersionNumber(jsonRPC, app_.config().betaRpcApi);
        }

        if (apiVersion == rpc::kApiInvalidVersion)
        {
            resource::Consumer usage = chargeMalformed(credentials);
            if (!batch)
            {
                httpReply(400, jss::invalid_API_version.cStr(), output, rpcJ);
                return;
            }
            bool const dropped = usage.disconnect(journal_);
            json::Value r(json::ValueType::Object);
            r[jss::request] = jsonRPC;
            r[jss::error] = makeJsonError(kWrongVersion, jss::invalid_API_version.cStr());
            reply.append(r);
            if (dropped)
            {
                break;
            }
            continue;
        }

        /* ------------------------------------------------------------------ */
        auto required = Role::FORBID;
        if (jsonRPC.isMember(jss::method) && jsonRPC[jss::method].isString())
        {
            required = rpc::roleRequired(
                apiVersion, app_.config().betaRpcApi, jsonRPC[jss::method].asString());
        }

        auto const role = requestRole(required, port, credentials, remoteIPAddress, user);

        resource::Consumer usage =
            requestInboundEndpoint(resourceManager_, remoteIPAddress, role, user, forwardedFor);
        if (!isUnlimited(role) && usage.disconnect(journal_))
        {
            if (!batch)
            {
                httpReply(503, "Server is overloaded", output, rpcJ);
                return;
            }
            json::Value r = jsonRPC;
            r[jss::error] = makeJsonError(kServerOverloaded, "Server is overloaded");
            reply.append(r);
            break;
        }

        if (role == Role::FORBID)
        {
            usage.charge(resource::kFeeMalformedRpc);
            if (!batch)
            {
                httpReply(403, "Forbidden", output, rpcJ);
                return;
            }
            json::Value r = jsonRPC;
            r[jss::error] = makeJsonError(kForbidden, "Forbidden");
            reply.append(r);
            continue;
        }

        if (!jsonRPC.isMember(jss::method) || jsonRPC[jss::method].isNull())
        {
            usage.charge(resource::kFeeMalformedRpc);
            if (!batch)
            {
                httpReply(400, "Null method", output, rpcJ);
                return;
            }
            json::Value r = jsonRPC;
            r[jss::error] = makeJsonError(kMethodNotFound, "Null method");
            reply.append(r);
            continue;
        }

        json::Value const& method = jsonRPC[jss::method];
        if (!method.isString())
        {
            usage.charge(resource::kFeeMalformedRpc);
            if (!batch)
            {
                httpReply(400, "method is not string", output, rpcJ);
                return;
            }
            json::Value r = jsonRPC;
            r[jss::error] = makeJsonError(kMethodNotFound, "method is not string");
            reply.append(r);
            continue;
        }

        std::string const strMethod = method.asString();
        if (strMethod.empty())
        {
            usage.charge(resource::kFeeMalformedRpc);
            if (!batch)
            {
                httpReply(400, "method is empty", output, rpcJ);
                return;
            }
            json::Value r = jsonRPC;
            r[jss::error] = makeJsonError(kMethodNotFound, "method is empty");
            reply.append(r);
            continue;
        }

        // Extract request parameters from the request Json as `params`.
        //
        // If the field "params" is empty, `params` is an empty object.
        //
        // Otherwise, that field must be an array of length 1 (why?)
        // and we take that first entry and validate that it's an object.
        json::Value params;
        if (!batch)
        {
            params = jsonRPC[jss::params];
            if (!params)
            {
                params = json::Value(json::ValueType::Object);
            }
            else if (!params.isArray() || params.size() != 1)
            {
                usage.charge(resource::kFeeMalformedRpc);
                httpReply(400, "params unparsable", output, rpcJ);
                return;
            }
            else
            {
                params = std::move(params[0u]);
                if (!params.isObjectOrNull())
                {
                    usage.charge(resource::kFeeMalformedRpc);
                    httpReply(400, "params unparsable", output, rpcJ);
                    return;
                }
            }
        }
        else  // batch
        {
            params = jsonRPC;
        }

        std::string ripplerpc{rpc::kRippleRpcVersion1};
        if (params.isMember(jss::ripplerpc))
        {
            if (!params[jss::ripplerpc].isString())
            {
                usage.charge(resource::kFeeMalformedRpc);
                if (!batch)
                {
                    httpReply(400, "ripplerpc is not a string", output, rpcJ);
                    return;
                }

                json::Value r = jsonRPC;
                r[jss::error] = makeJsonError(kMethodNotFound, "ripplerpc is not a string");
                reply.append(r);
                continue;
            }
            ripplerpc = params[jss::ripplerpc].asString();
        }

        /**
         * Clear header-assigned values if not positively identified from a
         * secureGateway.
         */
        if (role != Role::IDENTIFIED && role != Role::PROXY)
        {
            forwardedFor.remove_suffix(forwardedFor.size());
            user.remove_suffix(user.size());
        }

        JLOG(journal_.debug()) << "Query: " << strMethod << params;

        // Provide the JSON-RPC method as the field "command" in the request.
        params[jss::command] = strMethod;
        JLOG(journal_.trace()) << "doRpcCommand:" << strMethod << ":" << params;

        resource::Charge loadType = resource::kFeeReferenceRpc;

        rpc::JsonContext context{
            {
                .j = journal_,
                .app = app_,
                .loadType = loadType,
                .netOps = networkOPs_,
                .ledgerMaster = app_.getLedgerMaster(),
                .consumer = usage,
                .role = role,
                .coro = coro,
                .infoSub = InfoSub::Pointer(),
                .apiVersion = apiVersion,
            },
            params,
            {.user = user, .forwardedFor = forwardedFor},
        };
        json::Value result;

        auto const start = std::chrono::system_clock::now();

        try
        {
            rpc::doCommand(context, result);
        }
        catch (std::exception const& ex)
        {
            // LCOV_EXCL_START
            result = rpc::makeError(RpcInternal);
            JLOG(journal_.error())
                << "Internal error : " << ex.what()
                << " when processing request: " << json::Compact{json::Value{params}};
            // LCOV_EXCL_STOP
        }

        auto const end = std::chrono::system_clock::now();

        logDuration(params, end - start, journal_);

        usage.charge(loadType);
        if (usage.warn())
            result[jss::warning] = jss::load;

        json::Value r(json::ValueType::Object);
        if (ripplerpc >= rpc::kRippleRpcVersion2)
        {
            if (result.isMember(jss::error))
            {
                result[jss::status] = jss::error;
                result["code"] = result[jss::error_code];
                result["message"] = result[jss::error_message];
                result.removeMember(jss::error_message);
                JLOG(journal_.debug())
                    << "rpcError: " << result[jss::error] << ": " << result[jss::error_message];
                r[jss::error] = std::move(result);
            }
            else
            {
                result[jss::status] = jss::success;
                r[jss::result] = std::move(result);
            }
        }
        else
        {
            // Always report "status".  On an error report the request as
            // received.
            if (result.isMember(jss::error))
            {
                auto rq = params;

                if (rq.isObject())
                {  // But mask potentially sensitive information.
                    if (rq.isMember(jss::passphrase.cStr()))
                        rq[jss::passphrase.cStr()] = "<masked>";
                    if (rq.isMember(jss::secret.cStr()))
                        rq[jss::secret.cStr()] = "<masked>";
                    if (rq.isMember(jss::seed.cStr()))
                        rq[jss::seed.cStr()] = "<masked>";
                    if (rq.isMember(jss::seed_hex.cStr()))
                        rq[jss::seed_hex.cStr()] = "<masked>";
                }

                result[jss::status] = jss::error;
                result[jss::request] = rq;

                JLOG(journal_.debug())
                    << "rpcError: " << result[jss::error] << ": " << result[jss::error_message];
            }
            else
            {
                result[jss::status] = jss::success;
            }
            r[jss::result] = std::move(result);
        }

        if (params.isMember(jss::jsonrpc))
            r[jss::jsonrpc] = params[jss::jsonrpc];
        if (params.isMember(jss::ripplerpc))
            r[jss::ripplerpc] = params[jss::ripplerpc];
        if (params.isMember(jss::id))
            r[jss::id] = params[jss::id];
        if (batch)
        {
            reply.append(std::move(r));
        }
        else
        {
            reply = std::move(r);
        }

        if (reply.isMember(jss::result) && reply[jss::result].isMember(jss::result))
        {
            reply = reply[jss::result];
            if (reply.isMember(jss::status))
            {
                reply[jss::result][jss::status] = reply[jss::status];
                reply.removeMember(jss::status);
            }
        }
    }

    // If we're returning an error_code, use that to determine the HTTP status.
    int const httpStatus = [&reply] {
        // This feature is enabled with ripplerpc version 3.0 and above.
        // Before ripplerpc version 3.0 always return 200.
        // If there's an error_code, use that to determine the HTTP Status.
        if ((reply.isMember(jss::ripplerpc) && reply[jss::ripplerpc].isString() &&
             reply[jss::ripplerpc].asString() >= rpc::kRippleRpcVersion3) &&
            (reply.isMember(jss::error) && reply[jss::error].isMember(jss::error_code) &&
             reply[jss::error][jss::error_code].isInt()))
        {
            int const errCode = reply[jss::error][jss::error_code].asInt();
            return rpc::errorCodeHttpStatus(static_cast<ErrorCodeI>(errCode));
        }
        // Return OK.
        return 200;
    }();

    auto response = to_string(reply);

    rpcTime_.notify(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::high_resolution_clock::now() - start));
    ++rpcRequests_;
    rpcSize_.notify(beast::insight::Event::ValueType{response.size()});

    response += '\n';

    if (auto const stream = journal_.debug())
    {
        static int const kMaxSize = 10000;
        if (response.size() <= kMaxSize)
        {
            stream << "Reply: " << response;
        }
        else
        {
            stream << "Reply: " << response.substr(0, kMaxSize);
        }
    }

    httpReply(httpStatus, response, output, rpcJ);
}

//------------------------------------------------------------------------------

/*  This response is used with load balancing.
    If the server is overloaded, status 500 is reported. Otherwise status 200
    is reported, meaning the server can accept more connections.
*/
Handoff
ServerHandler::statusResponse(HttpRequestType const& request) const
{
    using namespace boost::beast::http;
    Handoff handoff;
    response<string_body> msg;
    std::string reason;
    if (app_.serverOkay(reason))
    {
        msg.result(boost::beast::http::status::ok);
        msg.body() = "<!DOCTYPE html><html><head><title>Test page for " + systemName() +
            "</title></head><body><h1>Test</h1><p>This page shows " + systemName() +
            " http(s) connectivity is working.</p></body></html>";
    }
    else
    {
        msg.result(boost::beast::http::status::internal_server_error);
        msg.body() = "<HTML><BODY>Server cannot accept clients: " + reason + "</BODY></HTML>";
    }
    msg.version(request.version());
    msg.insert("Server", build_info::getFullVersionString());
    msg.insert("Content-Type", "text/html");
    msg.insert("Connection", "close");
    msg.prepare_payload();
    handoff.response = std::make_shared<SimpleWriter>(msg);
    return handoff;
}

//------------------------------------------------------------------------------

void
ServerHandler::Setup::makeContexts()
{
    for (auto& p : ports)
    {
        if (p.secure())
        {
            if (p.sslKey.empty() && p.sslCert.empty() && p.sslChain.empty())
            {
                p.context = makeSslContext(p.sslCiphers);
            }
            else
            {
                p.context = makeSslContextAuthed(p.sslKey, p.sslCert, p.sslChain, p.sslCiphers);
            }
        }
        else
        {
            p.context =
                std::make_shared<boost::asio::ssl::context>(boost::asio::ssl::context::sslv23);
        }
    }
}

/**
 * Makes a port from a parsed port section. Writes the reason to `log` and
 * throws std::exception when the section has no `ip`, no `port` or no
 * `protocol`.
 *
 * @param parsed The parsed section.
 * @param log The stream for the error messages.
 * @return The port, with no SSL context.
 */
static Port
toPort(ParsedPort const& parsed, std::ostream& log)
{
    Port p;
    p.name = parsed.name;

    if (!parsed.ip)
    {
        log << "Missing 'ip' in [" << p.name << "]";
        Throw<std::exception>();
    }
    p.ip = *parsed.ip;

    if (!parsed.port)
    {
        log << "Missing 'port' in [" << p.name << "]";
        Throw<std::exception>();
    }
    p.port = *parsed.port;

    if (parsed.protocol.empty())
    {
        log << "Missing 'protocol' in [" << p.name << "]";
        Throw<std::exception>();
    }
    p.protocol = parsed.protocol;

    p.user = parsed.user;
    p.password = parsed.password;
    p.adminUser = parsed.adminUser;
    p.adminPassword = parsed.adminPassword;
    p.sslKey = parsed.sslKey;
    p.sslCert = parsed.sslCert;
    p.sslChain = parsed.sslChain;
    p.sslCiphers = parsed.sslCiphers;
    p.pmdOptions = parsed.pmdOptions;
    p.wsQueueLimit = parsed.wsQueueLimit;
    p.limit = parsed.limit;
    p.adminNetsV4 = parsed.adminNetsV4;
    p.adminNetsV6 = parsed.adminNetsV6;
    p.secureGatewayNetsV4 = parsed.secureGatewayNetsV4;
    p.secureGatewayNetsV6 = parsed.secureGatewayNetsV6;

    return p;
}

/**
 * Makes the ports that the `[server]` section names. Each port starts from the
 * values of `[server]`, and the gRPC port is skipped. On a stand-alone server
 * the `peer` protocol is removed from each port, and a port that has no other
 * protocol is removed.
 *
 * Writes the reason to `log` and throws std::exception when `[server]` or a
 * section that it names is absent, when a port is not complete, when a value
 * of `[server]` or of a port section is not valid, or when more than one port
 * has `peer` on a server that is not stand-alone. Writes a warning when no port
 * has `peer` on such a server.
 *
 * @param config The configuration.
 * @param log The stream for the error messages and the warnings.
 * @return The ports.
 */
static std::vector<Port>
parsePorts(Config const& config, std::ostream& log)
{
    std::vector<Port> result;

    if (!config.exists(Sections::kServer))
    {
        log << "Required section [server] is missing";
        Throw<std::exception>();
    }

    ParsedPort common;
    parsePort(common, config[Sections::kServer], log);

    auto const& names = config.section(Sections::kServer).values();
    result.reserve(names.size());
    for (auto const& name : names)
    {
        if (!config.exists(name))
        {
            log << "Missing section: [" << name << "]";
            Throw<std::exception>();
        }

        // grpc ports are parsed by GRPCServer class. Do not validate
        // grpc port information in this file.
        if (name == Sections::kPortGrpc)
            continue;

        ParsedPort parsed = common;
        parsePort(parsed, config[name], log);
        result.push_back(toPort(parsed, log));
    }

    if (config.standalone())
    {
        auto it = result.begin();

        while (it != result.end())
        {
            auto& p = it->protocol;

            // Remove the peer protocol, and if that would
            // leave the port empty, remove the port as well
            if ((p.erase("peer") != 0u) && p.empty())
            {
                it = result.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    else
    {
        auto const count = std::ranges::count_if(
            result, [](Port const& p) { return p.protocol.contains("peer"); });

        if (count > 1)
        {
            log << "Error: More than one peer protocol configured in [server]";
            Throw<std::exception>();
        }

        if (count == 0)
            log << "Warning: No peer protocol configured";
    }

    return result;
}

/**
 * Fills the client part of a setup from its first port with `http` or `https`.
 * Changes nothing when there is no such port. A port with an unspecified
 * address gives the loopback address.
 *
 * @param setup The setup, with its ports filled.
 */
static void
setupClient(ServerHandler::Setup& setup)
{
    decltype(setup.ports)::const_iterator iter;
    for (iter = setup.ports.cbegin(); iter != setup.ports.cend(); ++iter)
    {
        if (iter->protocol.contains("http") || iter->protocol.contains("https"))
            break;
    }
    if (iter == setup.ports.cend())
        return;
    setup.client.secure = iter->protocol.contains("https");
    if (beast::ip::isUnspecified(iter->ip))
    {
        // VFALCO HACK! to make localhost work
        setup.client.ip = iter->ip.is_v6() ? "::1" : "127.0.0.1";
    }
    else
    {
        setup.client.ip = iter->ip.to_string();
    }
    setup.client.port = iter->port;
    setup.client.user = iter->user;
    setup.client.password = iter->password;
    setup.client.adminUser = iter->adminUser;
    setup.client.adminPassword = iter->adminPassword;
}

/**
 * Fills the overlay part of a setup from its first port with `peer`. Without
 * such a port the overlay endpoint is a default endpoint.
 *
 * @param setup The setup, with its ports filled.
 */
static void
setupOverlay(ServerHandler::Setup& setup)
{
    auto const iter = std::ranges::find_if(
        setup.ports, [](Port const& port) { return port.protocol.contains("peer"); });
    if (iter == setup.ports.cend())
    {
        setup.overlay = {};
        return;
    }
    setup.overlay = {iter->ip, iter->port};
}

ServerHandler::Setup
setupServerHandler(Config const& config, std::ostream& log)
{
    ServerHandler::Setup setup;
    setup.ports = parsePorts(config, log);

    setupClient(setup);
    setupOverlay(setup);

    return setup;
}

void
checkDisabledPublicRpcs(Config const& config, std::ostream& log)
{
    std::vector<std::string_view> unknown;
    for (auto const& name : config.disabledPublicRpcs())
    {
        if (!std::ranges::binary_search(
                rpc::getHandlerNames(), std::string_view{name}, {}, &NullTerminatedView::view))
            unknown.emplace_back(name);
    }

    if (unknown.empty())
        return;

    log << "Unknown methods in [" << Sections::kDisabledPublicRpcs << "]: ";
    for (std::size_t i = 0; i < unknown.size(); ++i)
        log << (i == 0 ? "'" : ", '") << unknown[i] << "'";
    Throw<std::exception>();
}

std::unique_ptr<ServerHandler>
makeServerHandler(
    Application& app,
    boost::asio::io_context& ioContext,
    JobQueue& jobQueue,
    NetworkOPs& networkOPs,
    resource::Manager& resourceManager,
    CollectorManager& cm)
{
    return std::make_unique<ServerHandler>(
        ServerHandler::ServerHandlerCreator(),
        app,
        ioContext,
        jobQueue,
        networkOPs,
        resourceManager,
        cm);
}

}  // namespace xrpl
