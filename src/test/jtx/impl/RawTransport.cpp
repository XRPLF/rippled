#include <test/jtx/RawTransport.h>

#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/config/Constants.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/system/detail/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace xrpl::test {

namespace {

namespace asio = boost::asio;
namespace http = boost::beast::http;

using tcp = asio::ip::tcp;
using HttpRequest = http::request<http::string_body>;
using WebSocketStream = boost::beast::websocket::stream<tcp::socket>;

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
close(tcp::socket& socket)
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

/**
 * Opens an HTTP connection.
 *
 * @param socket The socket to connect. It is closed when the connect fails.
 * @param endpoint The address and the port of the server.
 * @throws boost::system::system_error when the connect fails or reaches the
 *         time limit.
 */
asio::awaitable<void>
connect(tcp::socket& socket, tcp::endpoint endpoint)
{
    auto const [ec] = co_await socket.async_connect(endpoint, withinTimeLimit());
    if (ec)
    {
        close(socket);
        throw boost::system::system_error{timedOutWhenCancelled(ec)};
    }
}

/**
 * Sends one HTTP request on an open connection and reads the reply.
 *
 * @param socket The socket of the connection. It is closed after an error and
 *        after a reply that ends the connection.
 * @param buffer The read buffer of the connection.
 * @param request The request to send.
 * @return The reply, or nullopt when the connection ended before a byte of
 *         the reply arrived.
 * @throws boost::system::system_error when the connection fails after a part
 *         of the reply arrived, and when a step reaches the time limit.
 */
asio::awaitable<std::optional<RawReply>>
exchangeHttp(tcp::socket& socket, boost::beast::flat_buffer& buffer, HttpRequest request)
{
    http::response_parser<http::string_body> parser;
    auto ec = std::get<0>(co_await http::async_write(socket, request, withinTimeLimit()));
    if (!ec)
        ec = std::get<0>(co_await http::async_read(socket, buffer, parser, withinTimeLimit()));
    if (ec)
    {
        close(socket);
        ec = timedOutWhenCancelled(ec);
        if (parser.got_some() || ec == asio::error::timed_out)
            throw boost::system::system_error{ec};
        co_return std::nullopt;
    }

    auto response = parser.release();
    if (!response.keep_alive())
        close(socket);
    co_return RawReply{.status = response.result(), .body = std::move(response.body())};
}

/**
 * Connects a WebSocket stream and does the handshake.
 *
 * @param stream The stream to open.
 * @param endpoint The address and the port of the server.
 * @throws boost::system::system_error when the connect or the handshake fails
 *         or reaches the time limit.
 */
asio::awaitable<void>
openWebSocket(WebSocketStream& stream, tcp::endpoint endpoint)
{
    auto ec = std::get<0>(co_await stream.next_layer().async_connect(endpoint, withinTimeLimit()));
    if (!ec)
    {
        auto const host = std::format("{}:{}", endpoint.address().to_string(), endpoint.port());
        ec = std::get<0>(co_await stream.async_handshake(host, "/", withinTimeLimit()));
    }
    if (ec)
    {
        close(stream.next_layer());
        throw boost::system::system_error{timedOutWhenCancelled(ec)};
    }
}

/**
 * Sends one WebSocket frame and reads the next frame.
 *
 * @param stream The open stream. Its socket is closed after an error.
 * @param frame The text to send.
 * @return The text of the frame that the server sent, or nullopt when a step
 *         failed or reached the time limit.
 */
asio::awaitable<std::optional<std::string>>
exchangeWebSocket(WebSocketStream& stream, std::string frame)
{
    boost::beast::flat_buffer buffer;
    auto ec = std::get<0>(co_await stream.async_write(asio::buffer(frame), withinTimeLimit()));
    if (!ec)
        ec = std::get<0>(co_await stream.async_read(buffer, withinTimeLimit()));
    if (ec)
    {
        close(stream.next_layer());
        co_return std::nullopt;
    }
    co_return boost::beast::buffers_to_string(buffer.data());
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

RawReply
RawHttpConnection::post(std::string const& body, boost::beast::http::fields const& fields)
{
    HttpRequest request{http::verb::post, "/", 11};
    for (auto const& field : fields)
        request.insert(field.name_string(), field.value());
    request.set(http::field::host, "localhost");
    request.set(http::field::content_type, "application/json; charset=UTF-8");
    request.body() = body;
    request.prepare_payload();

    // Sends the request, on a new connection when none is open.
    auto const exchange = [&]() {
        if (!socket_.is_open())
        {
            runToEnd(ioc_, connect(socket_, endpoint_));
            buffer_.clear();
            ++connects_;
        }
        return runToEnd(ioc_, exchangeHttp(socket_, buffer_, request));
    };

    auto const reused = socket_.is_open();
    auto reply = exchange();
    if (!reply && reused)
        reply = exchange();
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
    runToEnd(ioc_, openWebSocket(stream_, portEndpoint(env, Sections::kPortWs)));
}

std::optional<std::string>
RawWebSocket::exchange(std::string_view frame)
{
    return runToEnd(ioc_, exchangeWebSocket(stream_, std::string{frame}));
}

}  // namespace xrpl::test
