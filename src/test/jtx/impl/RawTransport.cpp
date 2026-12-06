#include <test/jtx/RawTransport.h>

#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/basics/base64.h>
#include <xrpl/config/Constants.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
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

namespace {

namespace asio = boost::asio;
namespace http = boost::beast::http;

/**
 * @return The completion token of one step of an exchange. The step is
 *         awaited, it is cancelled when it reaches kRawTransportTimeLimit, and
 *         its error is the first member of its result.
 */
[[nodiscard]] auto
withinTimeLimit()
{
    return asio::cancel_after(kRawTransportTimeLimit, asio::as_tuple(asio::use_awaitable));
}

/**
 * Names the error of a step that the time limit cancelled.
 *
 * @param ec The error of a step that used withinTimeLimit().
 * @return boost::asio::error::timed_out when the step was cancelled, which
 *         only the time limit does, and @p ec otherwise.
 */
[[nodiscard]] boost::system::error_code
timedOutWhenCancelled(boost::system::error_code const& ec)
{
    return ec == asio::error::operation_aborted ? asio::error::timed_out : ec;
}

/**
 * Closes a socket and ignores the error of the close.
 *
 * @param socket The socket to close.
 */
void
close(asio::ip::tcp::socket& socket)
{
    boost::system::error_code ignored;
    socket.close(ignored);
}

/**
 * Runs one coroutine to its end on a context that has no other work.
 *
 * @tparam T The type of the result of the coroutine.
 * @param ioc The context that runs the coroutine.
 * @param task The coroutine.
 * @return The result of the coroutine.
 * @throws What the coroutine throws.
 */
template <class T>
T
runToEnd(asio::io_context& ioc, asio::awaitable<T> task)
{
    auto result = asio::co_spawn(ioc, std::move(task), asio::use_future);
    ioc.restart();
    ioc.run();
    return result.get();
}

}  // namespace

boost::asio::ip::tcp::endpoint
portEndpoint(jtx::Env& env, char const* section)
{
    auto const& port = env.app().config()[section];
    auto const ip = port.get<std::string>(Keys::kIp);
    auto const number = port.get<std::uint16_t>(Keys::kPort);
    if (!ip || !number)
        throw std::runtime_error{std::format("[{}] has no address or no port", section)};
    return {boost::asio::ip::make_address(*ip), *number};
}

RawHttpConnection::RawHttpConnection(jtx::Env& env)
    : endpoint_(portEndpoint(env, Sections::kPortRpc))
{
}

asio::awaitable<void>
RawHttpConnection::connect()
{
    auto const [ec] = co_await socket_.async_connect(endpoint_, withinTimeLimit());
    if (ec)
    {
        close(socket_);
        throw boost::system::system_error{timedOutWhenCancelled(ec)};
    }
    buffer_.clear();
    ++connects_;
}

asio::awaitable<std::optional<RawReply>>
RawHttpConnection::exchange(std::string body, boost::beast::http::fields fields)
{
    http::request<http::string_body> request{http::verb::post, "/", 11};
    for (auto const& field : fields)
        request.insert(field.name_string(), field.value());
    request.set(http::field::host, "localhost");
    request.set(http::field::content_type, "application/json; charset=UTF-8");
    request.body() = std::move(body);
    request.prepare_payload();

    http::response_parser<http::string_body> parser;
    auto ec = std::get<0>(co_await http::async_write(socket_, request, withinTimeLimit()));
    if (!ec)
        ec = std::get<0>(co_await http::async_read(socket_, buffer_, parser, withinTimeLimit()));
    if (ec)
    {
        close(socket_);
        ec = timedOutWhenCancelled(ec);
        if (parser.got_some() || ec == asio::error::timed_out)
            throw boost::system::system_error{ec};
        co_return std::nullopt;
    }

    auto response = parser.release();
    if (!response.keep_alive())
        close(socket_);
    co_return RawReply{.status = response.result(), .body = std::move(response.body())};
}

RawReply
RawHttpConnection::post(std::string const& body, boost::beast::http::fields const& fields)
{
    // Sends the request, on a new connection when none is open.
    auto const send = [&] {
        if (!socket_.is_open())
            runToEnd(ioc_, connect());
        return runToEnd(ioc_, exchange(body, fields));
    };

    auto const reused = socket_.is_open();
    auto reply = send();
    if (!reply && reused)
        reply = send();
    if (!reply)
        throw boost::system::system_error{http::error::end_of_stream};
    return std::move(*reply);
}

std::size_t
RawHttpConnection::connects() const
{
    return connects_;
}

RawReply
rawPost(jtx::Env& env, std::string const& body, boost::beast::http::fields const& fields)
{
    return RawHttpConnection{env}.post(body, fields);
}

RawWebSocket::RawWebSocket(jtx::Env& env)
{
    runToEnd(ioc_, open(portEndpoint(env, Sections::kPortWs)));
}

asio::awaitable<void>
RawWebSocket::open(boost::asio::ip::tcp::endpoint endpoint)
{
    auto ec = std::get<0>(co_await stream_.next_layer().async_connect(endpoint, withinTimeLimit()));
    if (!ec)
    {
        auto const host = std::format("{}:{}", endpoint.address().to_string(), endpoint.port());
        ec = std::get<0>(co_await stream_.async_handshake(host, "/", withinTimeLimit()));
    }
    if (ec)
    {
        close(stream_.next_layer());
        throw boost::system::system_error{timedOutWhenCancelled(ec)};
    }
}

asio::awaitable<std::optional<std::string>>
RawWebSocket::exchangeFrame(std::string frame)
{
    boost::beast::flat_buffer buffer;
    auto ec = std::get<0>(co_await stream_.async_write(asio::buffer(frame), withinTimeLimit()));
    if (!ec)
    {
        ec = std::get<0>(co_await stream_.async_read(buffer, withinTimeLimit()));
        if (ec)
            closed_ = ec == boost::beast::websocket::error::closed;
    }
    if (ec)
    {
        close(stream_.next_layer());
        co_return std::nullopt;
    }
    co_return boost::beast::buffers_to_string(buffer.data());
}

std::optional<std::string>
RawWebSocket::exchange(std::string_view frame)
{
    return runToEnd(ioc_, exchangeFrame(std::string{frame}));
}

bool
RawWebSocket::closed() const
{
    return closed_;
}

StandInHttpServer::StandInHttpServer(std::string_view body, http::status status)
    : reply_(
          std::format(
              "HTTP/1.1 {} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n"
              "Connection: close\r\n\r\n{}",
              static_cast<unsigned>(status),
              std::string_view{http::obsolete_reason(status)},
              body.size(),
              body))
{
    asio::co_spawn(ioc_, serve(), asio::detached);
    thread_ = std::thread{[this] { ioc_.run(); }};
}

StandInHttpServer::~StandInHttpServer()
{
    ioc_.stop();
    thread_.join();
}

std::uint16_t
StandInHttpServer::port() const
{
    return acceptor_.local_endpoint().port();
}

std::string
StandInHttpServer::url() const
{
    return std::format("http://127.0.0.1:{}/", port());
}

std::vector<StandInHttpServer::Request>
StandInHttpServer::requests(std::size_t atLeast)
{
    std::unique_lock lock{mutex_};
    arrived_.wait_for(lock, kRawTransportTimeLimit, [&] { return requests_.size() >= atLeast; });
    return requests_;
}

asio::awaitable<void>
StandInHttpServer::serve()
{
    // The error of each step is the first member of its result.
    auto const awaited = asio::as_tuple(asio::use_awaitable);

    while (true)
    {
        asio::ip::tcp::socket socket{ioc_};
        if (std::get<0>(co_await acceptor_.async_accept(socket, awaited)))
            co_return;

        boost::beast::flat_buffer buffer;
        http::request<http::string_body> request;
        if (std::get<0>(co_await http::async_read(socket, buffer, request, awaited)))
            continue;
        {
            std::scoped_lock const lock{mutex_};
            requests_.push_back({
                .authorization = std::string{request[http::field::authorization]},
                .body = request.body(),
            });
        }
        arrived_.notify_all();

        co_await asio::async_write(socket, asio::buffer(reply_), awaited);
        boost::system::error_code ec;
        socket.shutdown(asio::ip::tcp::socket::shutdown_send, ec);

        // Read until the client closes, so that the reply is not lost to a reset.
        std::array<char, 1024> rest{};
        while (!ec)
            ec = std::get<0>(co_await socket.async_read_some(asio::buffer(rest), awaited));
    }
}

std::string
basicAuthorization(std::string_view login)
{
    return std::format("Basic {}", base64Encode(login));
}

}  // namespace xrpl::test
