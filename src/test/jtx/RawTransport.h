#pragma once

#include <test/jtx/Env.h>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace xrpl::test {

/**
 * Reads the address of a port of the server of an environment.
 *
 * @param env The environment that runs the server.
 * @param section The config section of the port, for example
 *        Sections::kPortRpc.
 * @return The address and the port number.
 * @throws std::runtime_error when the section has no address or no port.
 */
[[nodiscard]] boost::asio::ip::tcp::endpoint
portEndpoint(jtx::Env& env, char const* section);

/**
 * The longest time that a raw transport waits for one step of an exchange:
 * the connect, the handshake, the write or the read.
 */
inline constexpr std::chrono::milliseconds kRawTransportTimeLimit{std::chrono::seconds{30}};

/**
 * One HTTP reply: its status and its body as the server sent it.
 */
struct RawReply
{
    boost::beast::http::status status{};
    std::string body;
};

/**
 * One HTTP connection to the RPC port of an environment, which stays open
 * between requests.
 *
 * Each post waits for its reply, so a reply belongs to the request before it.
 * The connection opens at the first post. It opens again after a reply that
 * ends the connection, and when the server closed the connection between two
 * requests.
 */
class RawHttpConnection
{
    boost::asio::ip::tcp::endpoint endpoint_;
    boost::asio::io_context ioc_;
    boost::asio::ip::tcp::socket socket_{ioc_};
    boost::beast::flat_buffer buffer_;
    std::size_t connects_ = 0;

    /**
     * Opens the connection and counts it.
     *
     * @throws boost::system::system_error when the connect fails or reaches
     *         the time limit. The socket is closed then.
     */
    [[nodiscard]] boost::asio::awaitable<void>
    connect();

    /**
     * Sends one request on the open connection and reads the reply. The
     * socket is closed after an error and after a reply that ends the
     * connection.
     *
     * @param body The text to post, as it is.
     * @param fields Extra headers to send.
     * @return The reply, or nullopt when the connection ended before a byte
     *         of the reply arrived.
     * @throws boost::system::system_error when the connection fails after a
     *         part of the reply arrived, and when a step reaches the time
     *         limit.
     */
    [[nodiscard]] boost::asio::awaitable<std::optional<RawReply>>
    exchange(std::string body, boost::beast::http::fields fields);

public:
    /**
     * @param env The environment that runs the server.
     */
    explicit RawHttpConnection(jtx::Env& env);

    /**
     * Posts @p body and waits for the reply.
     *
     * The server closes a connection that is idle for some seconds, and after
     * some replies. A request on such a connection gets no reply, and is sent
     * one more time on a new connection.
     *
     * @param body The text to post, as it is.
     * @param fields Extra headers to send.
     * @return The status and the body of the reply.
     * @throws boost::system::system_error when the connection cannot be
     *         opened, when it fails after a part of the reply arrived, when
     *         no reply arrives, or when a step reaches the time limit.
     */
    [[nodiscard]] RawReply
    post(std::string const& body, boost::beast::http::fields const& fields = {});

    /**
     * @return The number of connections that were opened so far.
     */
    [[nodiscard]] std::size_t
    connects() const;
};

/**
 * Posts @p body to the RPC port of @p env on a new connection and waits for
 * the reply.
 *
 * @param env The environment that runs the server.
 * @param body The text to post, as it is.
 * @param fields Extra headers to send.
 * @return The status and the body of the reply.
 * @throws boost::system::system_error when RawHttpConnection::post throws.
 */
[[nodiscard]] RawReply
rawPost(jtx::Env& env, std::string const& body, boost::beast::http::fields const& fields = {});

/**
 * One WebSocket connection to `[port_ws]` of an environment, for a frame that
 * the test client cannot build. It returns each reply as the text of its
 * frame.
 */
class RawWebSocket
{
    boost::asio::io_context ioc_;
    boost::beast::websocket::stream<boost::asio::ip::tcp::socket> stream_{ioc_};
    bool closed_ = false;  ///< A read ended because the server closed the connection.

    /**
     * Connects the stream and does the handshake.
     *
     * @param endpoint The address and the port of the server.
     * @throws boost::system::system_error when the connect or the handshake
     *         fails or reaches the time limit. The socket is closed then.
     */
    [[nodiscard]] boost::asio::awaitable<void>
    open(boost::asio::ip::tcp::endpoint endpoint);

    /**
     * Sends one frame and reads the next frame. The socket is closed after an
     * error. A read that fails records in closed_ whether the server closed
     * the connection.
     *
     * @param frame The text to send.
     * @return The text of the frame that the server sent, or nullopt when a
     *         step failed or reached the time limit.
     */
    [[nodiscard]] boost::asio::awaitable<std::optional<std::string>>
    exchangeFrame(std::string frame);

public:
    /**
     * Connects to `[port_ws]` of an environment and does the handshake.
     *
     * @param env The environment that runs the server.
     * @throws boost::system::system_error when the connect or the handshake
     *         fails or reaches the time limit.
     */
    explicit RawWebSocket(jtx::Env& env);

    /**
     * Sends one frame and reads the next frame.
     *
     * @param frame The text to send, as it is.
     * @return The text of the frame that the server sent, or nullopt when the
     *         server closed the connection, a step reached the time limit or
     *         a step failed with another error. closed() is true only for the
     *         first.
     */
    [[nodiscard]] std::optional<std::string>
    exchange(std::string_view frame);

    /**
     * @return Whether a read of exchange() ended because the server closed the
     *         connection. A read that reached the time limit does not count.
     */
    [[nodiscard]] bool
    closed() const;
};

/**
 * An HTTP server that records each request and answers with a fixed status
 * and body.
 *
 * It serves one connection at a time on its own thread. It sends the header
 * and the body of its reply in one write.
 */
class StandInHttpServer
{
public:
    /**
     * What the server received in one request.
     */
    struct Request
    {
        std::string authorization;
        std::string body;
    };

    /**
     * Starts the server on a free port of the loopback address.
     *
     * @param body The body of each reply.
     * @param status The HTTP status of each reply.
     */
    explicit StandInHttpServer(
        std::string_view body = R"({"result":{}})",
        boost::beast::http::status status = boost::beast::http::status::ok);

    ~StandInHttpServer();

    StandInHttpServer(StandInHttpServer const&) = delete;
    StandInHttpServer&
    operator=(StandInHttpServer const&) = delete;

    /**
     * @return The port that the server listens on.
     */
    [[nodiscard]] std::uint16_t
    port() const;

    /**
     * @return The url of the server.
     */
    [[nodiscard]] std::string
    url() const;

    /**
     * Waits for a number of requests, for a bounded time.
     *
     * @param atLeast The number of requests to wait for.
     * @return Each request that the server received so far.
     */
    [[nodiscard]] std::vector<Request>
    requests(std::size_t atLeast = 1);

private:
    /**
     * Accepts connections until the context stops.
     */
    [[nodiscard]] boost::asio::awaitable<void>
    serve();

    std::string reply_;
    boost::asio::io_context ioc_;
    boost::asio::ip::tcp::acceptor acceptor_{
        ioc_,
        boost::asio::ip::tcp::endpoint{boost::asio::ip::make_address("127.0.0.1"), 0}};
    std::mutex mutex_;
    std::condition_variable arrived_;
    std::vector<Request> requests_;
    std::thread thread_;
};

/**
 * Returns the value of an `Authorization` header of the Basic scheme.
 *
 * @param login The user and the password, as `user:password`.
 * @return The value, as StandInHttpServer::Request::authorization has it.
 */
[[nodiscard]] std::string
basicAuthorization(std::string_view login);

}  // namespace xrpl::test
