#pragma once

#include <xrpld/app/main/Application.h>
#include <xrpld/app/main/CollectorManager.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/detail/WSInfoSub.h>

#include <xrpl/beast/insight/Counter.h>
#include <xrpl/beast/insight/Event.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/json_value.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/Port.h>
#include <xrpl/server/Server.h>  // IWYU pragma: keep
#include <xrpl/server/Session.h>
#include <xrpl/server/WSSession.h>

#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>
#include <boost/utility/string_view.hpp>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl {

/**
 * Orders ports by their names.
 *
 * @param lhs The first port.
 * @param rhs The second port.
 * @return True when the name of `lhs` is less than the name of `rhs`.
 */
inline bool
operator<(Port const& lhs, Port const& rhs)
{
    return lhs.name < rhs.name;
}

class ServerHandler
{
public:
    struct Setup
    {
        /**
         * Makes a setup with no ports, a default client configuration and a
         * default overlay endpoint.
         */
        explicit Setup() = default;

        std::vector<Port> ports;

        // Memberspace
        struct ClientT
        {
            /**
             * Makes a client configuration with empty strings, port 0 and
             * `secure` as false.
             */
            explicit ClientT() = default;

            bool secure = false;
            std::string ip;
            std::uint16_t port = 0;
            std::string user;
            std::string password;
            std::string adminUser;
            std::string adminPassword;
        };

        // Configuration when acting in client role
        ClientT client;

        // Configuration for the Overlay
        boost::asio::ip::tcp::endpoint overlay;

        /**
         * Makes the SSL context of each port. A secure port with no key, no
         * certificate and no chain gets the context of makeSslContext. A secure
         * port with one of them gets the context of makeSslContextAuthed. A
         * port that is not secure (see Port::secure) gets an `sslv23` context
         * with no more configuration.
         */
        void
        makeContexts();
    };

private:
    using SocketType = boost::beast::tcp_stream;
    using StreamType = boost::beast::ssl_stream<SocketType>;

    Application& app_;
    resource::Manager& resourceManager_;
    beast::Journal journal_;
    NetworkOPs& networkOPs_;
    std::unique_ptr<Server> server_;
    Setup setup_;
    Endpoints endpoints_;
    JobQueue& jobQueue_;
    beast::insight::Counter rpcRequests_;
    beast::insight::Event rpcSize_;
    beast::insight::Event rpcTime_;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool stopped_{false};
    std::map<std::reference_wrapper<Port const>, int> count_;

    // A private type used to restrict access to the ServerHandler constructor.
    struct ServerHandlerCreator
    {
        /**
         * Makes the tag that the constructor of ServerHandler takes.
         */
        explicit ServerHandlerCreator() = default;
    };

    // Friend declaration that allows make_ServerHandler to access the
    // private type that restricts access to the ServerHandler ctor.
    friend std::unique_ptr<ServerHandler>
    makeServerHandler(
        Application& app,
        boost::asio::io_context&,
        JobQueue&,
        NetworkOPs&,
        resource::Manager&,
        CollectorManager& cm);

public:
    /**
     * Makes the handler, its server and the `rpc` metrics `requests`, `size`
     * and `time`.
     *
     * @param app The application.
     * @param ioContext The I/O context of the server.
     * @param jobQueue The job queue that runs the requests.
     * @param networkOPs The network operations that each WebSocket subscriber
     *        and each HTTP request uses.
     * @param resourceManager The resource manager that gives each WebSocket
     *        connection and each HTTP request its consumer.
     * @param cm The collector manager that gives the `rpc` metrics group.
     *
     * @note The constructor is public so that std::make_unique can call it. Its
     *       first parameter, which has no name and a private type, limits the
     *       callers to makeServerHandler.
     */
    ServerHandler(
        ServerHandlerCreator const&,
        Application& app,
        boost::asio::io_context& ioContext,
        JobQueue& jobQueue,
        NetworkOPs& networkOPs,
        resource::Manager& resourceManager,
        CollectorManager& cm);

    ~ServerHandler();

    using Output = json::Output;

    /**
     * Stores the setup and opens its ports on the server. For each port that
     * the server opened, a port number of 0 becomes the number of the opened
     * endpoint. The same applies to a client port of 0 when the port has `http`
     * or `https`, and to an overlay port of 0 when the port has `peer`.
     *
     * @param setup The setup to store.
     * @param journal A journal.
     *
     * @note The function does not read @p journal.
     */
    void
    setup(Setup const& setup, beast::Journal journal);

    /**
     * Returns the stored setup.
     *
     * @return The setup, with the port numbers that the other overload
     *         corrected.
     */
    [[nodiscard]] Setup const&
    setup() const
    {
        return setup_;
    }

    /**
     * Returns the endpoints that the server opened.
     *
     * @return The endpoint of each opened port, by the name of the port. Empty
     *         before the first call of setup with a setup.
     */
    [[nodiscard]] Endpoints const&
    endpoints() const
    {
        return endpoints_;
    }

    /**
     * Closes the server and blocks until onStopped runs.
     */
    void
    stop();

    //
    // Handler
    //

    /**
     * Largest request this handler accepts, in bytes.
     *
     * The WebSocket transport reads at most this much, so it refuses exactly
     * what this handler would refuse.
     */
    static std::size_t
    maxRequestSize();

    /**
     * Counts a new connection on its port and decides if the server keeps it.
     *
     * @param session The session of the connection. It gives the port.
     * @param endpoint The remote endpoint, for the log.
     * @return False when the port has a limit and the count of the port, which
     *         includes this connection, is at or above the limit. True
     *         otherwise.
     *
     * @note The count of the port increases also when the result is false.
     */
    bool
    onAccept(Session& session, boost::asio::ip::tcp::endpoint endpoint);

    /**
     * Decides what occurs with the first request of a connection.
     *
     * A WebSocket upgrade on a port with a WebSocket protocol becomes a
     * WebSocket session with a WSInfoSub and a resource consumer. On a
     * different port the upgrade gets the status 401, and it gets the status
     * 500 when the upgrade throws. A request with a `bundle` on a port with the
     * `peer` protocol goes to the overlay. A GET of `/` with no body and HTTP
     * 1.1 or later on a WebSocket port gets statusResponse.
     *
     * @param session The session of the connection.
     * @param bundle The SSL stream of the connection, or null.
     * @param request The request.
     * @param remoteAddress The remote endpoint of the connection.
     * @return A handoff with `moved` as true after an upgrade, the handoff of
     *         the overlay, a handoff with a response, or a default handoff when
     *         the handler does nothing with the request.
     */
    Handoff
    onHandoff(
        Session& session,
        std::unique_ptr<StreamType>&& bundle,
        HttpRequestType&& request,
        boost::asio::ip::tcp::endpoint const& remoteAddress);

    /**
     * Calls the other overload with a null SSL stream.
     *
     * @param session The session of the connection.
     * @param request The request.
     * @param remoteAddress The remote endpoint of the connection.
     * @return The handoff of the other overload.
     */
    Handoff
    onHandoff(
        Session& session,
        HttpRequestType&& request,  // NOLINT(cppcoreguidelines-rvalue-reference-param-not-moved)
        boost::asio::ip::tcp::endpoint const& remoteAddress)
    {
        return onHandoff(session, {}, std::forward<HttpRequestType>(request), remoteAddress);
    }

    /**
     * Handles one HTTP request of a session.
     *
     * Answers 403 and closes the session when the port does not serve HTTP, or
     * when the port has a user and a password and the request does not carry
     * them. Each other request is posted to the job queue, where processSession
     * answers it. Answers 503 and closes the session when the job queue refuses
     * the job.
     *
     * @param session The session that received the request.
     */
    void
    onRequest(Session& session);

    /**
     * Handles one WebSocket message of a session. Posts a coroutine to the job
     * queue. The coroutine calls processSession and sends the response to the
     * session.
     *
     * Sends an object with the error `jsonInvalid` when the message is larger
     * than rpc::tuning::kMaxRequestSize, is not JSON, or is not a JSON object.
     * Closes the session when the job queue refuses the coroutine.
     *
     * @param session The session that received the message.
     * @param buffers The bytes of the message.
     */
    void
    onWSMessage(
        std::shared_ptr<WSSession> session,
        std::vector<boost::asio::const_buffer> const& buffers);

    /**
     * Decreases the connection count of the port of a session.
     *
     * @param session The session that closed. It gives the port.
     *
     * @note The error code parameter has no name and the function does not read
     *       it.
     */
    void
    onClose(Session& session, boost::system::error_code const&);

    /**
     * Records that the server stopped and wakes one thread that waits in stop.
     *
     * @note The parameter has no name and the function does not read it.
     */
    void
    onStopped(Server&);

private:
    /**
     * Runs one WebSocket request and builds its response. Runs in a coroutine.
     *
     * Finds the API version and the role of the request, calls rpc::doCommand
     * and charges the consumer of the session. In the error response of a
     * command, the copy of the request has `<masked>` in place of the values of
     * `passphrase`, `secret`, `seed` and `seed_hex`.
     *
     * @param session The session that received the request.
     * @param coro The coroutine that runs the request.
     * @param jv The request.
     * @return The response, with `type` as `response`, with `status`, and with
     *         the `id`, `jsonrpc`, `ripplerpc` and `api_version` of the
     *         request. The error is `invalid_API_version` or `missingCommand`
     *         when the request has no valid API version or no valid command,
     *         and `forbidden` when the role does not permit the command.
     *
     * @note When the consumer of the session must disconnect, the function
     *       closes the session and returns only the error `slowDown`, with no
     *       `type`, `status` or `id`.
     */
    json::Value
    processSession(
        std::shared_ptr<WSSession> const& session,
        std::shared_ptr<JobQueue::Coro> const& coro,
        json::Value const& jv);

    /**
     * Runs the HTTP request of a session through processRequest. Runs in a
     * coroutine. Then completes the session when the request asks for
     * keep-alive, and closes the session when it does not.
     *
     * @param session The session that received the request.
     * @param coro The coroutine that runs the request.
     */
    void
    processSession(std::shared_ptr<Session> const&, std::shared_ptr<JobQueue::Coro> coro);

    /**
     * Runs one JSON-RPC request, or each request of a `batch` request, and
     * writes the HTTP response.
     *
     * For each request the function finds the API version and the role, makes
     * the resource consumer of the remote address, calls rpc::doCommand and
     * charges the consumer. The HTTP status of the response is 200. When the
     * reply has `ripplerpc` 3.0 or later and an error code, the status comes
     * from rpc::errorCodeHttpStatus.
     *
     * A request that is not valid and is not in a batch gets an HTTP status
     * with a reason and no JSON: 400 for a body that is too large, is not a
     * JSON object, or has an API version, a method, `params` or `ripplerpc`
     * that is not valid, 403 for a role that is forbidden, and 503 for a
     * consumer that must disconnect. In a batch, the reply of that request has
     * an `error` object in place of the status.
     *
     * @param port The port that received the request.
     * @param request The body of the HTTP request.
     * @param remoteIPAddress The remote address of the request.
     * @param output The function that writes the response.
     * @param coro The coroutine that runs the request.
     * @param forwardedFor The client address that the request headers name.
     * @param user The value of the `X-User` header, or an empty view.
     *
     * @note The function calls requestRole with @p user, and then clears
     *       @p forwardedFor and @p user before the command runs when the role
     *       is not Role::IDENTIFIED or Role::PROXY. In a batch, the cleared
     *       values stay empty for each request that follows.
     */
    void
    processRequest(
        Port const& port,
        std::string const& request,
        beast::ip::Endpoint const& remoteIPAddress,
        Output const&,
        std::shared_ptr<JobQueue::Coro> coro,
        std::string_view forwardedFor,
        std::string_view user);

    /**
     * Builds the HTTP response to a status request.
     *
     * @param request The request. It gives the HTTP version of the response.
     * @return A handoff whose response has the status 200 and a test page when
     *         Application::serverOkay is true, and the status 500 and the
     *         reason when it is false.
     */
    [[nodiscard]] Handoff
    statusResponse(HttpRequestType const& request) const;
};

/**
 * Builds the setup from the configuration: the ports that `[server]` names (but
 * not the gRPC port), the client configuration from the first port with `http`
 * or `https`, and the overlay endpoint from the first port with `peer`. On a
 * stand-alone server the `peer` protocol is removed from each port, and a port
 * that has no other protocol is removed.
 *
 * Writes the reason to `log` and throws std::exception when `[server]` or a
 * section that it names is absent, when a port has no `ip`, `port` or
 * `protocol`, when a value of `[server]` or of a port section is not valid, or
 * when more than one port has `peer` on a server that is not stand-alone.
 *
 * @param c The configuration.
 * @param log The stream for the error messages and the warnings.
 * @return The setup. The ports have no SSL contexts until Setup::makeContexts.
 */
ServerHandler::Setup
setupServerHandler(Config const& c, std::ostream& log);

/**
 * Check that every line of [disabled_public_rpcs] names a method.
 *
 * @param config The config to check.
 * @param log The stream that names every unknown method, on one line.
 * @throws std::exception if a line is not the name of a method.
 */
void
checkDisabledPublicRpcs(Config const& config, std::ostream& log);

/**
 * Makes a ServerHandler.
 *
 * @param app The application.
 * @param ioContext The I/O context of the server.
 * @param jobQueue The job queue that runs the requests.
 * @param networkOPs The network operations that each WebSocket subscriber and
 *        each HTTP request uses.
 * @param resourceManager The resource manager that gives each WebSocket
 *        connection and each HTTP request its consumer.
 * @param cm The collector manager that gives the `rpc` metrics group.
 * @return The handler. It is not null.
 */
std::unique_ptr<ServerHandler>
makeServerHandler(
    Application& app,
    boost::asio::io_context&,
    JobQueue&,
    NetworkOPs&,
    resource::Manager&,
    CollectorManager& cm);

}  // namespace xrpl
