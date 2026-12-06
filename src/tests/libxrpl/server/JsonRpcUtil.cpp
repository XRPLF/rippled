#include <xrpl/server/detail/JsonRpcUtil.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/SecretFilter.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>

#include <format>
#include <set>
#include <string>
#include <string_view>

namespace xrpl {

namespace {

/**
 * The start of the log line of a reply. The status and the text follow it.
 */
constexpr std::string_view kReplyLine = "HTTP Reply ";

/**
 * Returns the body of an HTTP reply, which is the text after the blank line
 * that ends the header.
 *
 * @param reply The bytes of the reply.
 * @return The body, or an empty text when the reply has no blank line.
 */
[[nodiscard]] std::string_view
bodyOf(std::string_view reply)
{
    constexpr std::string_view kHeaderEnd = "\r\n\r\n";
    auto const at = reply.find(kHeaderEnd);
    return at == std::string_view::npos ? std::string_view{} : reply.substr(at + kHeaderEnd.size());
}

/**
 * Builds a batch reply that holds two generated wallets, each with its
 * seed.
 *
 * @param first The seed of the first wallet.
 * @param second The seed of the second wallet.
 * @return The reply.
 */
[[nodiscard]] json::Value
twoWallets(std::string_view first, std::string_view second)
{
    json::Value reply(json::ValueType::Array);
    for (auto const seed : {first, second})
    {
        json::Value result(json::ValueType::Object);
        result[jss::account_id] = "rSomeAccount";
        result[jss::master_seed] = std::string{seed};
        result[jss::status] = "success";

        json::Value entry(json::ValueType::Object);
        entry[jss::result] = result;
        reply.append(entry);
    }
    return reply;
}

/**
 * Writes a reply with httpTextReply() and returns its bytes.
 *
 * @param status The HTTP status of the reply.
 * @return The header and the body of the reply.
 */
[[nodiscard]] std::string
reply(int status)
{
    std::string written;
    httpTextReply(
        status, "{}", json::stringOutput(written), beast::Journal{beast::Journal::getNullSink()});
    return written;
}

/**
 * Returns the status line of an HTTP reply, without its line end.
 *
 * @param reply The bytes of the reply.
 * @return The first line, or the whole text when it has no line end.
 */
[[nodiscard]] std::string_view
statusLine(std::string_view reply)
{
    return reply.substr(0, reply.find("\r\n"));
}

}  // namespace

struct JsonRpcUtilTest : ::testing::Test
{
    /**
     * Receives each log line of a reply.
     */
    test::CaptureSink sink{beast::Severity::Trace};

    /**
     * Receives the bytes of a reply.
     */
    std::string written;
};

TEST_F(JsonRpcUtilTest, text_reply_is_logged_with_its_status_and_text)
{
    httpTextReply(403, "Forbidden", json::stringOutput(written), beast::Journal{sink});

    EXPECT_EQ(sink.messages(), std::format("{}403 Forbidden\n", kReplyLine));
    EXPECT_TRUE(written.starts_with("HTTP/1.1 403 Forbidden\r\n"));
    EXPECT_TRUE(written.contains("Content-Length: 11\r\n"));
    EXPECT_EQ(bodyOf(written), "Forbidden\r\n");
}

TEST_F(JsonRpcUtilTest, text_reply_is_logged_and_written_whole)
{
    std::string const text(2 * Logs::kMaximumMessageCharacters, 'x');

    httpTextReply(400, text, json::stringOutput(written), beast::Journal{sink});

    EXPECT_EQ(sink.messages(), std::format("{}400 {}\n", kReplyLine, text));
    EXPECT_EQ(bodyOf(written), std::format("{}\r\n", text));
}

TEST_F(JsonRpcUtilTest, json_reply_without_secret_is_logged_as_sent)
{
    json::Value value(json::ValueType::Object);
    value[jss::result][jss::status] = "success";
    value[jss::result][jss::ledger_index] = 5;
    auto const serialized = to_string(value);

    auto const size = httpJsonReply(200, value, json::stringOutput(written), beast::Journal{sink});

    // The line end of the body is sent, and it is not counted and not logged.
    EXPECT_EQ(size, serialized.size());
    EXPECT_EQ(sink.messages(), std::format("{}200 {}\n", kReplyLine, serialized));
    EXPECT_TRUE(written.starts_with("HTTP/1.1 200 OK\r\n"));
    EXPECT_TRUE(written.contains(std::format("Content-Length: {}", serialized.size() + 3)));
    EXPECT_EQ(bodyOf(written), std::format("{}\n\r\n", serialized));
}

TEST_F(JsonRpcUtilTest, json_reply_with_two_wallets_is_logged_with_each_key_masked)
{
    constexpr std::string_view kFirstSeed = "snFirstGeneratedSeed";
    constexpr std::string_view kSecondSeed = "snSecondGeneratedSeed";
    auto const value = twoWallets(kFirstSeed, kSecondSeed);
    auto const serialized = to_string(value);

    auto const size = httpJsonReply(200, value, json::stringOutput(written), beast::Journal{sink});

    // The client receives both keys.
    EXPECT_TRUE(serialized.contains(kFirstSeed));
    EXPECT_TRUE(serialized.contains(kSecondSeed));
    EXPECT_EQ(size, serialized.size());
    EXPECT_EQ(bodyOf(written), std::format("{}\n\r\n", serialized));

    // The log line holds the value with the mask in place of each key.
    EXPECT_EQ(
        sink.messages(), std::format("{}200 {}\n", kReplyLine, to_string(rpc::maskSecrets(value))));
    EXPECT_FALSE(sink.messages().contains(kFirstSeed));
    EXPECT_FALSE(sink.messages().contains(kSecondSeed));
}

TEST_F(JsonRpcUtilTest, inactive_stream_gets_nothing_and_the_reply_is_written)
{
    auto const value = twoWallets("snFirstGeneratedSeed", "snSecondGeneratedSeed");

    // The reply line is at trace, so a sink at debug receives nothing.
    sink.threshold(beast::Severity::Debug);
    httpTextReply(403, "Forbidden", json::stringOutput(written), beast::Journal{sink});
    auto const size = httpJsonReply(200, value, json::stringOutput(written), beast::Journal{sink});

    auto const serialized = to_string(value);
    EXPECT_TRUE(sink.messages().empty());
    EXPECT_EQ(size, serialized.size());
    EXPECT_TRUE(written.ends_with(std::format("{}\n\r\n", serialized)));
}

TEST_F(JsonRpcUtilTest, json_reply_keeps_a_request_secret_masked_for_the_client)
{
    constexpr std::string_view kTyped = "typed-passphrase";

    json::Value request(json::ValueType::Object);
    request[jss::passphrase] = std::string{kTyped};

    // The caller masks the request where it copies it into the reply.
    json::Value value(json::ValueType::Object);
    value[jss::result][jss::master_seed] = "snGeneratedSeed";
    value[jss::result][jss::request] = rpc::maskSecrets(request);

    httpJsonReply(200, value, json::stringOutput(written), beast::Journal{sink});

    // The client receives the generated key, and the mask in place of what it sent.
    EXPECT_EQ(
        bodyOf(written),
        R"({"result":{"master_seed":"snGeneratedSeed","request":{"passphrase":"<masked>"}}})"
        "\n\r\n");

    // The log line holds neither.
    EXPECT_EQ(
        sink.messages(),
        std::format(
            "{}200 {}\n",
            kReplyLine,
            R"({"result":{"master_seed":"<masked>","request":{"passphrase":"<masked>"}}})"));
}

TEST_F(JsonRpcUtilTest, status_line_names_the_status)
{
    // The three arms of the writer: 200 as a literal, and the phrases of this server.
    EXPECT_EQ(statusLine(reply(200)), "HTTP/1.1 200 OK");
    EXPECT_EQ(statusLine(reply(401)), "HTTP/1.1 401 Authorization Required");
    EXPECT_EQ(statusLine(reply(503)), "HTTP/1.1 503 Server is overloaded");

    // Each other status has the phrase of the Beast registry.
    EXPECT_EQ(statusLine(reply(402)), "HTTP/1.1 402 Payment Required");

    // A number that is not a status has the placeholder phrase of the registry.
    EXPECT_EQ(statusLine(reply(999)), "HTTP/1.1 999 <unknown-status>");

    // A 401 with an empty body has the header of each other reply.
    writeHttpReply(401, "", json::stringOutput(written));
    EXPECT_EQ(statusLine(written), "HTTP/1.1 401 Authorization Required");
    EXPECT_TRUE(written.contains("Content-Type: application/json; charset=UTF-8\r\n"));
    EXPECT_EQ(bodyOf(written), "\r\n");
}

TEST_F(JsonRpcUtilTest, each_status_of_the_error_table_has_a_status_line)
{
    std::set<int> statuses;
    for (int code = RpcBadSyntax; code <= RpcLast; ++code)
    {
        // A number with no row reports the status of the placeholder row.
        statuses.insert(rpc::getErrorInfo(static_cast<ErrorCodeI>(code)).httpStatus);
    }
    EXPECT_GT(statuses.size(), 1u);

    for (int const status : statuses)
    {
        auto const line = std::string{statusLine(reply(status))};
        auto const prefix = std::format("HTTP/1.1 {} ", status);
        EXPECT_TRUE(line.starts_with(prefix)) << "status " << status << ", line " << line;

        // The registry has a phrase for each status of the table.
        EXPECT_GT(line.size(), prefix.size()) << "status " << status;
        EXPECT_FALSE(line.contains("unknown-status")) << "status " << status;
    }
}

}  // namespace xrpl
