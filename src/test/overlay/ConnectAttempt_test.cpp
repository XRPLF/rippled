#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/overlay/detail/ConnectAttempt.h>
#include <xrpld/overlay/detail/OverlayImpl.h>

#include <xrpl/basics/make_SSLContext.h>
#include <xrpl/beast/net/IPAddressConversion.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/JsonPropertyStream.h>
#include <xrpl/peerfinder/Slot.h>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>  // IWYU pragma: keep
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace xrpl::test {

using namespace jtx;

class ConnectAttempt_test : public beast::unit_test::Suite
{
    using Clock = std::chrono::steady_clock;
    using ErrorCode = boost::system::error_code;

    static constexpr std::chrono::milliseconds kReadTimeout{50};
    static constexpr std::chrono::seconds kDeadline{5};

    /**
     * A TLS listener that completes the handshake, reads one HTTP request and
     * never replies. Its coroutine holds it alive, so it outlives the test's handle.
     */
    class SilentServer : public std::enable_shared_from_this<SilentServer>
    {
        using SocketType = boost::asio::ip::tcp::socket;

        std::shared_ptr<boost::asio::ssl::context> context_{makeSslContext("")};
        boost::asio::strand<boost::asio::io_context::executor_type> strand_;
        boost::asio::ip::tcp::acceptor acceptor_;
        boost::asio::ssl::stream<SocketType> stream_;
        std::promise<void> requestRead_;
        std::promise<Clock::time_point> clientClosed_;

    public:
        explicit SilentServer(boost::asio::io_context& ioContext)
            : strand_(boost::asio::make_strand(ioContext))
            , acceptor_(strand_, {boost::asio::ip::address_v4::loopback(), 0})
            , stream_(strand_, *context_)
        {
        }

        boost::asio::ip::tcp::endpoint
        endpoint() const
        {
            return acceptor_.local_endpoint();
        }

        std::future<void>
        requestRead()
        {
            return requestRead_.get_future();
        }

        std::future<Clock::time_point>
        clientClosed()
        {
            return clientClosed_.get_future();
        }

        void
        start()
        {
            boost::asio::co_spawn(strand_, serve(shared_from_this()), boost::asio::detached);
        }

        void
        stop()
        {
            boost::asio::post(strand_, [self = shared_from_this()] {
                ErrorCode ec;
                self->acceptor_.close(ec);
                self->stream_.next_layer().close(ec);
            });
        }

    private:
        // A failure before the request is read throws out of the coroutine, which
        // `detached` discards; the test sees it as a future that never becomes ready.
        static boost::asio::awaitable<void>
        serve(std::shared_ptr<SilentServer> self)
        {
            using boost::asio::use_awaitable;

            co_await self->acceptor_.async_accept(self->stream_.next_layer(), use_awaitable);
            co_await self->stream_.async_handshake(
                boost::asio::ssl::stream_base::server, use_awaitable);

            boost::beast::flat_buffer buffer;
            boost::beast::http::request<boost::beast::http::empty_body> request;
            co_await boost::beast::http::async_read(self->stream_, buffer, request, use_awaitable);
            self->requestRead_.set_value();

            std::array<char, 64> discard{};
            ErrorCode ec;
            while (!ec)
            {
                co_await self->stream_.async_read_some(
                    boost::asio::buffer(discard), boost::asio::redirect_error(use_awaitable, ec));
            }
            self->clientClosed_.set_value(Clock::now());
        }
    };

    static int
    attempts(OverlayImpl& overlay)
    {
        JsonPropertyStream stream;
        overlay.peerFinder().writeOne(stream);
        return stream.top()["peerfinder"]["counts"]["connect"].asInt();
    }

    template <class Predicate>
    static bool
    eventually(Predicate const& predicate)
    {
        auto const until = Clock::now() + kDeadline;
        while (!predicate())
        {
            if (Clock::now() >= until)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        return true;
    }

    void
    testResponseReadTimeout()
    {
        testcase("response read timeout");

        Env env{*this, envconfig()};
        auto& overlay = dynamic_cast<OverlayImpl&>(env.app().getOverlay());

        auto const server = std::make_shared<SilentServer>(env.app().getIOContext());
        auto const requestRead = server->requestRead();
        auto clientClosed = server->clientClosed();
        server->start();

        auto const remote = beast::IPAddressConversion::fromAsio(server->endpoint());
        auto const attemptsBefore = attempts(overlay);

        auto [slot, result] = overlay.peerFinder().newOutboundSlot(remote);
        if (!BEAST_EXPECT(slot))
            return;
        BEAST_EXPECT(attempts(overlay) == attemptsBefore + 1);
        std::weak_ptr<peer_finder::Slot> const weakSlot = slot;

        auto attempt = std::make_shared<ConnectAttempt>(
            env.app(),
            env.app().getIOContext(),
            server->endpoint(),
            overlay.resourceManager().newOutboundEndpoint(remote),
            overlay.setup().context,
            1,
            slot,
            env.app().getJournal("Peer"),
            overlay,
            kReadTimeout);
        std::weak_ptr<ConnectAttempt> const weakAttempt = attempt;
        slot.reset();
        auto const started = Clock::now();
        attempt->run();
        attempt.reset();

        BEAST_EXPECT(requestRead.wait_for(kDeadline) == std::future_status::ready);
        // Closing before the read timeout means the attempt failed for some other reason.
        if (BEAST_EXPECT(clientClosed.wait_for(kDeadline) == std::future_status::ready))
            BEAST_EXPECT(clientClosed.get() - started >= kReadTimeout);

        // The attempt expires before its destructor returns the slot, so wait on
        // the slot, which peerfinder drops only once it has stopped counting it.
        BEAST_EXPECT(eventually([&] { return weakSlot.expired(); }));
        BEAST_EXPECT(attempts(overlay) == attemptsBefore);

        // A failed run leaves the attempt pending on the shared io_context.
        if (auto const pending = weakAttempt.lock())
            pending->stop();
        eventually([&] { return weakAttempt.expired(); });
        server->stop();
    }

public:
    void
    run() override
    {
        testResponseReadTimeout();
    }
};

BEAST_DEFINE_TESTSUITE(ConnectAttempt, overlay, xrpl);

}  // namespace xrpl::test
