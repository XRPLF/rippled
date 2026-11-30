#pragma once

#include <xrpld/rpc/Role.h>

#include <xrpl/beast/net/IPAddressConversion.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/server/InfoSub.h>
#include <xrpl/server/WSSession.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace xrpl {

class WSInfoSub : public InfoSub
{
    std::weak_ptr<WSSession> ws_;
    std::string user_;
    std::string fwdfor_;

public:
    /**
     * Makes the subscriber of a WebSocket session. When the remote address of
     * the session is in the secure gateway networks of its port, the
     * constructor stores the `X-User` header and the forwarded-for address of
     * the upgrade request.
     *
     * @param source The subscription source.
     * @param ws The session. The subscriber keeps a weak pointer to it.
     */
    WSInfoSub(Source& source, std::shared_ptr<WSSession> const& ws) : InfoSub(source), ws_(ws)
    {
        auto const& h = ws->request();
        if (ipAllowed(
                beast::IPAddressConversion::fromAsio(ws->remoteEndpoint()).address(),
                ws->port().secureGatewayNetsV4,
                ws->port().secureGatewayNetsV6))
        {
            auto const it = h.find("X-User");
            if (it != h.end())
                user_ = it->value();
            fwdfor_ = std::string(::xrpl::forwardedFor(h));
        }
    }

    /**
     * Returns the user that a secure gateway named.
     *
     * @return The value of the `X-User` header, or an empty string when the
     *         remote address is not a secure gateway or the header is absent.
     */
    [[nodiscard]] std::string_view
    user() const
    {
        return user_;
    }

    /**
     * Returns the client address that a secure gateway named.
     *
     * @return The result of xrpl::forwardedFor for the upgrade request, or an
     *         empty string when the remote address is not a secure gateway.
     */
    [[nodiscard]] std::string_view
    forwardedFor() const
    {
        return fwdfor_;
    }

    /**
     * Writes @p jv to the WebSocket session as compact JSON, if the session is
     * still alive. The second parameter (the broadcast flag) is not read.
     *
     * @param jv The message.
     */
    void
    send(json::Value const& jv, bool) override
    {
        auto const sp = ws_.lock();
        if (!sp)
            return;
        boost::beast::multi_buffer sb;
        json::stream(jv, [&](void const* data, std::size_t n) {
            sb.commit(boost::asio::buffer_copy(sb.prepare(n), boost::asio::buffer(data, n)));
        });
        auto const m = std::make_shared<StreambufWSMsg<decltype(sb)>>(std::move(sb));
        sp->send(m);
    }
};

}  // namespace xrpl
