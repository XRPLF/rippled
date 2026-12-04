#include <xrpl/server/detail/JSONRPCUtil.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/SystemParameters.h>

#include <boost/beast/http/status.hpp>

#include <cstddef>
#include <ctime>
#include <format>
#include <string>
#include <string_view>

namespace xrpl {

std::string
getHTTPHeaderTimestamp()
{
    // CHECKME This is probably called often enough that optimizing it makes
    //         sense. There's no point in doing all this work if this function
    //         gets called multiple times a second.
    char buffer[96];
    time_t now = 0;
    time(&now);
    struct tm nowGmt{};
#ifndef _MSC_VER
    gmtime_r(&now, &nowGmt);
#else
    gmtime_s(&nowGmt, &now);
#endif
    strftime(buffer, sizeof(buffer), "Date: %a, %d %b %Y %H:%M:%S +0000\r\n", &nowGmt);
    return std::string(buffer);
}

void
writeHttpReply(int status, std::string_view body, json::Output const& output)
{
    switch (status)
    {
        // The status of each successful reply, with no lookup.
        case 200:
            output("HTTP/1.1 200 OK\r\n");
            break;
        // The phrases of this server for 401 and 503.
        case 401:
            output("HTTP/1.1 401 Authorization Required\r\n");
            break;
        case 503:
            output("HTTP/1.1 503 Server is overloaded\r\n");
            break;
        // The phrase of the Beast registry.
        default:
            output(
                std::format(
                    "HTTP/1.1 {} {}\r\n",
                    status,
                    boost::beast::http::obsolete_reason(
                        static_cast<boost::beast::http::status>(status))));
            break;
    }

    output(getHTTPHeaderTimestamp());

    output(
        "Connection: Keep-Alive\r\n"
        "Content-Length: ");

    // VFALCO TODO Determine if/when this header should be added
    // if (context.app.config().RPC_ALLOW_REMOTE)
    //    output ("Access-Control-Allow-Origin: *\r\n");

    output(std::to_string(body.size() + 2));
    output(
        "\r\n"
        "Content-Type: application/json; charset=UTF-8\r\n");

    output("Server: " + systemName() + "-json-rpc/");
    output(build_info::getFullVersionString());
    output(
        "\r\n"
        "\r\n");
    output(body);
    output("\r\n");
}

void
logHttpReply(beast::Journal j, int status, std::string_view text)
{
    JLOG(j.trace()) << "HTTP Reply " << status << ' ' << text;
}

void
httpTextReply(int status, std::string_view text, json::Output const& output, beast::Journal j)
{
    logHttpReply(j, status, text);
    writeHttpReply(status, text, output);
}

std::size_t
httpJsonReply(int status, json::Value const& reply, json::Output const& output, beast::Journal j)
{
    auto body = to_string(reply, json::SecretPolicy::RevealReply);
    auto const size = body.size();

    JLOG(j.trace()) << "HTTP Reply " << status << ' ' << reply;

    body += '\n';
    writeHttpReply(status, body, output);
    return size;
}

}  // namespace xrpl
