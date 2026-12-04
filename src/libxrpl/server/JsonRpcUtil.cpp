#include <xrpl/server/detail/JsonRpcUtil.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/BuildInfo.h>
#include <xrpl/protocol/SystemParameters.h>

#include <cstddef>
#include <ctime>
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
    if (body.empty() && status == 401)
    {
        output("HTTP/1.0 401 Authorization Required\r\n");
        output(getHTTPHeaderTimestamp());

        // CHECKME this returns a different version than the replies below. Is
        //         this by design or an accident or should it be using
        //         build_info::getFullVersionString () as well?
        output("Server: " + systemName() + "-json-rpc/v1");
        output("\r\n");

        // Be careful in modifying this! If you change the contents you MUST
        // update the Content-Length header as well to indicate the correct
        // size of the data.
        output(
            "WWW-Authenticate: Basic realm=\"jsonrpc\"\r\n"
            "Content-Type: text/html\r\n"
            "Content-Length: 296\r\n"
            "\r\n"
            "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 "
            "Transitional//EN\"\r\n"
            "\"http://www.w3.org/TR/1999/REC-html401-19991224/loose.dtd"
            "\">\r\n"
            "<HTML>\r\n"
            "<HEAD>\r\n"
            "<TITLE>Error</TITLE>\r\n"
            "<META HTTP-EQUIV='Content-Type' "
            "CONTENT='text/html; charset=ISO-8859-1'>\r\n"
            "</HEAD>\r\n"
            "<BODY><H1>401 Unauthorized.</H1></BODY>\r\n");

        return;
    }

    // NOLINTNEXTLINE(bugprone-switch-missing-default-case)
    switch (status)
    {
        case 200:
            output("HTTP/1.1 200 OK\r\n");
            break;
        case 202:
            output("HTTP/1.1 202 Accepted\r\n");
            break;
        case 400:
            output("HTTP/1.1 400 Bad Request\r\n");
            break;
        case 401:
            output("HTTP/1.1 401 Authorization Required\r\n");
            break;
        case 403:
            output("HTTP/1.1 403 Forbidden\r\n");
            break;
        case 404:
            output("HTTP/1.1 404 Not Found\r\n");
            break;
        case 405:
            output("HTTP/1.1 405 Method Not Allowed\r\n");
            break;
        case 429:
            output("HTTP/1.1 429 Too Many Requests\r\n");
            break;
        case 500:
            output("HTTP/1.1 500 Internal Server Error\r\n");
            break;
        case 501:
            output("HTTP/1.1 501 Not Implemented\r\n");
            break;
        case 503:
            output("HTTP/1.1 503 Server is overloaded\r\n");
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
    JLOG(j.trace()) << "HTTP Reply " << status << ' ' << Logs::capped(text);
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

    // The masked text serves the log line only, so it is made only when the trace stream is on.
    if (j.trace())
        logHttpReply(j, status, to_string(reply));

    body += '\n';
    writeHttpReply(status, body, output);
    return size;
}

}  // namespace xrpl
