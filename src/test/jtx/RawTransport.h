#pragma once

#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/basics/base64.h>
#include <xrpl/config/Constants.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/spawn.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/websocket/error.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/system/detail/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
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
[[nodiscard]] inline boost::asio::ip::tcp::endpoint
portEndpoint(jtx::Env& env, char const* section)
{
    auto const& port = env.app().config()[section];
    auto const ip = port.get<std::string>(Keys::kIp);
    auto const number = port.get<std::uint16_t>(Keys::kPort);
    if (!ip || !number)
        throw std::runtime_error{std::format("[{}] has no address or no port", section)};
    return {boost::asio::ip::make_address(*ip), *number};
}

/**
 * The longest time that a raw transport waits for one step of an exchange:
 * the connect, the handshake, the write or the read.
 */
inline constexpr std::chrono::milliseconds kRawTransportTimeLimit{std::chrono::seconds{30}};

/**
 * Runs one asynchronous operation of a socket to its end, for a bounded time.
 *
 * @param ioc The context of the socket. It has no other pending operation.
 * @param socket The socket of the operation. It is closed when the limit is
 *        reached.
 * @param limit The longest wait.
 * @param start Starts the operation. It gets the completion handler.
 * @return The error of the operation, or boost::asio::error::timed_out when
 *         the limit was reached.
 */
template <class Start>
[[nodiscard]] boost::system::error_code
runWithin(
    boost::asio::io_context& ioc,
    boost::asio::ip::tcp::socket& socket,
    std::chrono::milliseconds limit,
    Start&& start)
{
    boost::system::error_code result;
    std::forward<Start>(start)(
        [&result](boost::system::error_code const& ec, std::size_t = 0) { result = ec; });
    ioc.restart();
    ioc.run_for(limit);
    if (ioc.stopped())
        return result;

    // The close cancels the operation, and its handler runs before this function returns.
    boost::system::error_code ignored;
    socket.close(ignored);
    ioc.run();
    return boost::asio::error::timed_out;
}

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
     * Sends one request and reads the reply, on a new connection when none is
     * open.
     *
     * @param request The request to send.
     * @return The reply, or nullopt when the connection ended before a byte
     *         of the reply arrived.
     * @throws boost::system::system_error when the connection fails after a
     *         part of the reply arrived, when it cannot be opened, and when
     *         a step reaches the time limit.
     */
    [[nodiscard]] std::optional<RawReply>
    exchange(boost::beast::http::request<boost::beast::http::string_body> const& request)
    {
        namespace http = boost::beast::http;

        if (!socket_.is_open())
        {
            if (auto const ec =
                    runWithin(ioc_, socket_, kRawTransportTimeLimit, [this](auto&& handler) {
                        socket_.async_connect(endpoint_, std::forward<decltype(handler)>(handler));
                    }))
            {
                close();
                throw boost::system::system_error{ec};
            }
            buffer_.clear();
            ++connects_;
        }

        http::response_parser<http::string_body> parser;
        auto ec = runWithin(ioc_, socket_, kRawTransportTimeLimit, [&](auto&& handler) {
            http::async_write(socket_, request, std::forward<decltype(handler)>(handler));
        });
        if (!ec)
        {
            ec = runWithin(ioc_, socket_, kRawTransportTimeLimit, [&](auto&& handler) {
                http::async_read(
                    socket_, buffer_, parser, std::forward<decltype(handler)>(handler));
            });
        }
        if (ec)
        {
            close();
            if (parser.got_some() || ec == boost::asio::error::timed_out)
                throw boost::system::system_error{ec};
            return std::nullopt;
        }

        auto response = parser.release();
        if (!response.keep_alive())
            close();
        return RawReply{.status = response.result(), .body = std::move(response.body())};
    }

    /**
     * Closes the connection, so that the next request opens a new one.
     */
    void
    close()
    {
        boost::system::error_code ignored;
        socket_.close(ignored);
    }

public:
    /**
     * @param env The environment that runs the server.
     */
    explicit RawHttpConnection(jtx::Env& env) : endpoint_(portEndpoint(env, Sections::kPortRpc))
    {
    }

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
     * @throws boost::system::system_error when no reply arrives, or when a
     *         step reaches the time limit.
     */
    [[nodiscard]] RawReply
    post(std::string const& body, boost::beast::http::fields const& fields = {})
    {
        namespace http = boost::beast::http;

        http::request<http::string_body> request{http::verb::post, "/", 11};
        for (auto const& field : fields)
            request.insert(field.name_string(), field.value());
        request.set(http::field::host, "localhost");
        request.set(http::field::content_type, "application/json; charset=UTF-8");
        request.body() = body;
        request.prepare_payload();

        auto const reused = socket_.is_open();
        auto reply = exchange(request);
        if (!reply && reused)
            reply = exchange(request);
        if (!reply)
            throw boost::system::system_error{boost::beast::http::error::end_of_stream};
        return std::move(*reply);
    }

    /**
     * @return The number of connections that were opened so far.
     */
    [[nodiscard]] std::size_t
    connects() const
    {
        return connects_;
    }
};

/**
 * Posts @p body to the RPC port of @p env on a new connection and waits for
 * the reply.
 *
 * @param env The environment that runs the server.
 * @param body The text to post, as it is.
 * @param fields Extra headers to send.
 * @return The status and the body of the reply.
 */
[[nodiscard]] inline RawReply
rawPost(jtx::Env& env, std::string const& body, boost::beast::http::fields const& fields = {})
{
    return RawHttpConnection{env}.post(body, fields);
}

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
     * Runs one asynchronous operation of the stream to its end, for at most
     * the time limit.
     *
     * @param start Starts the operation. It gets the completion handler.
     * @return The error of the operation, or boost::asio::error::timed_out
     *         when the limit was reached.
     */
    template <class Start>
    [[nodiscard]] boost::system::error_code
    await(Start&& start)
    {
        return runWithin(
            ioc_, stream_.next_layer(), kRawTransportTimeLimit, std::forward<Start>(start));
    }

public:
    /**
     * Connects to `[port_ws]` of an environment and does the handshake.
     *
     * @param env The environment that runs the server.
     * @throws boost::system::system_error when the connect or the handshake
     *         fails or reaches the time limit.
     */
    explicit RawWebSocket(jtx::Env& env)
    {
        auto const endpoint = portEndpoint(env, Sections::kPortWs);
        auto ec = await([&](auto&& handler) {
            stream_.next_layer().async_connect(endpoint, std::forward<decltype(handler)>(handler));
        });
        if (!ec)
        {
            auto const host = std::format("{}:{}", endpoint.address().to_string(), endpoint.port());
            ec = await([&](auto&& handler) {
                stream_.async_handshake(host, "/", std::forward<decltype(handler)>(handler));
            });
        }
        if (ec)
            throw boost::system::system_error{ec};
    }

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
    exchange(std::string_view frame)
    {
        if (await([&](auto&& handler) {
                stream_.async_write(
                    boost::asio::buffer(frame), std::forward<decltype(handler)>(handler));
            }))
        {
            return std::nullopt;
        }

        boost::beast::flat_buffer buffer;
        if (auto const ec = await([&](auto&& handler) {
                stream_.async_read(buffer, std::forward<decltype(handler)>(handler));
            }))
        {
            closed_ = ec == boost::beast::websocket::error::closed;
            return std::nullopt;
        }
        return boost::beast::buffers_to_string(buffer.data());
    }

    /**
     * @return Whether a read of exchange() ended because the server closed the
     *         connection. A read that reached the time limit does not count.
     */
    [[nodiscard]] bool
    closed() const
    {
        return closed_;
    }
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
        boost::beast::http::status status = boost::beast::http::status::ok)
        : reply_(
              std::format(
                  "HTTP/1.1 {} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n"
                  "Connection: close\r\n\r\n{}",
                  static_cast<unsigned>(status),
                  std::string_view{boost::beast::http::obsolete_reason(status)},
                  body.size(),
                  body))
    {
        boost::asio::spawn(
            ioc_,
            [this](boost::asio::yield_context yield) { serve(yield); },
            boost::asio::detached);
        thread_ = std::thread{[this] { ioc_.run(); }};
    }

    ~StandInHttpServer()
    {
        ioc_.stop();
        thread_.join();
    }

    StandInHttpServer(StandInHttpServer const&) = delete;
    StandInHttpServer&
    operator=(StandInHttpServer const&) = delete;

    /**
     * @return The port that the server listens on.
     */
    [[nodiscard]] std::uint16_t
    port() const
    {
        return acceptor_.local_endpoint().port();
    }

    /**
     * @return The url of the server.
     */
    [[nodiscard]] std::string
    url() const
    {
        return std::format("http://127.0.0.1:{}/", port());
    }

    /**
     * Waits for a number of requests, for a bounded time.
     *
     * @param atLeast The number of requests to wait for.
     * @return Each request that the server received so far.
     */
    [[nodiscard]] std::vector<Request>
    requests(std::size_t atLeast = 1)
    {
        std::unique_lock lock{mutex_};
        arrived_.wait_for(
            lock, kRawTransportTimeLimit, [&] { return requests_.size() >= atLeast; });
        return requests_;
    }

private:
    /**
     * Accepts connections until the context stops.
     *
     * @param yield The coroutine that the server runs on.
     */
    void
    serve(boost::asio::yield_context yield)
    {
        namespace http = boost::beast::http;
        using Tcp = boost::asio::ip::tcp;

        while (true)
        {
            boost::system::error_code ec;
            Tcp::socket socket{ioc_};
            acceptor_.async_accept(socket, yield[ec]);
            if (ec)
                return;

            boost::beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::async_read(socket, buffer, request, yield[ec]);
            if (ec)
                continue;
            {
                std::scoped_lock const lock{mutex_};
                requests_.push_back({
                    .authorization = std::string{request[http::field::authorization]},
                    .body = request.body(),
                });
            }
            arrived_.notify_all();

            boost::asio::async_write(socket, boost::asio::buffer(reply_), yield[ec]);
            socket.shutdown(Tcp::socket::shutdown_send, ec);

            // Read until the client closes, so that the reply is not lost to a reset.
            std::array<char, 1024> rest{};
            while (!ec)
                socket.async_read_some(boost::asio::buffer(rest), yield[ec]);
        }
    }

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
[[nodiscard]] inline std::string
basicAuthorization(std::string_view login)
{
    return std::format("Basic {}", base64Encode(login));
}

}  // namespace xrpl::test
