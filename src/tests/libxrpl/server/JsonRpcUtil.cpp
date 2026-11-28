#include <xrpl/server/detail/JsonRpcUtil.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Output.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/SecretFilter.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>

#include <format>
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

TEST_F(JsonRpcUtilTest, logged_text_is_cut_at_the_cap_and_the_body_is_not)
{
    std::string const text(2 * Logs::kMaximumMessageCharacters, 'x');
    auto const prefix = std::format("{}400 ", kReplyLine);

    httpTextReply(400, text, json::stringOutput(written), beast::Journal{sink});

    // The sink ends each message with a newline.
    EXPECT_EQ(sink.messages().size(), prefix.size() + Logs::kMaximumMessageCharacters + 1);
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

struct JsonRpcUtilCapTest : JsonRpcUtilTest, ::testing::WithParamInterface<bool>
{
};

TEST_P(JsonRpcUtilCapTest, logged_json_reply_is_cut_at_the_cap)
{
    auto const prefix = std::format("{}200 ", kReplyLine);

    json::Value value(json::ValueType::Object);
    value["zfiller"] = std::string(2 * Logs::kMaximumMessageCharacters, 'z');

    // The parameter selects a reply that holds a secret.
    if (GetParam())
        value[jss::seed] = "snGeneratedSeed";
    auto const serialized = to_string(value);

    auto const size = httpJsonReply(200, value, json::stringOutput(written), beast::Journal{sink});

    EXPECT_EQ(sink.messages().size(), prefix.size() + Logs::kMaximumMessageCharacters + 1);
    EXPECT_EQ(size, serialized.size());
    EXPECT_EQ(bodyOf(written), std::format("{}\n\r\n", serialized));
}

INSTANTIATE_TEST_SUITE_P(
    JsonRpcUtil,
    JsonRpcUtilCapTest,
    ::testing::Bool(),
    [](::testing::TestParamInfo<bool> const& info) {
        return std::string{info.param ? "with_a_secret" : "without_a_secret"};
    });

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

}  // namespace xrpl
