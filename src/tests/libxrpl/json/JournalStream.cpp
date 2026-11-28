#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/json_writer.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/jss.h>

#include <gtest/gtest.h>
#include <helpers/CaptureSink.h>
#include <helpers/Named.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ios>
#include <string>

namespace xrpl {

namespace {

using test::Named;

constexpr auto kSensitive = "snoPBrXtMeMyMHUVTgbuqAfg1SUTb";

/**
 * Builds a request with a secret and a nested object.
 *
 * @return The request.
 */
json::Value
markedRequest()
{
    json::Value request(json::ValueType::Object);
    request[jss::method] = "sign";
    request[jss::secret] = kSensitive;
    request[jss::tx_json][jss::Account] = "rSomeAccount";
    json::markSecretMembers(request, json::SecretOrigin::Request);
    return request;
}

/**
 * A sink that is never active and counts each message that it receives.
 */
class CountingSink : public beast::Journal::Sink
{
public:
    CountingSink() : Sink{beast::Severity::Disabled, false}
    {
    }

    void
    write(beast::Severity /*level*/, std::string const& /*text*/) override
    {
        ++count;
    }

    void
    writeAlways(beast::Severity /*level*/, std::string const& /*text*/) override
    {
        ++count;
    }

    int count = 0;
};

/**
 * The types of a value that has children.
 */
constexpr auto kContainers = std::to_array<Named<json::ValueType>>({
    {.value = json::ValueType::Array, .name = "array"},
    {.value = json::ValueType::Object, .name = "object"},
});

struct JournalStreamTest : ::testing::Test
{
    /**
     * Receives each message at debug and above.
     */
    test::CaptureSink sink;

    /**
     * Writes to the sink.
     */
    beast::Journal const journal{sink};
};

}  // namespace

TEST_F(JournalStreamTest, value_is_one_compact_line_with_each_marked_value_masked)
{
    auto const request = markedRequest();

    journal.debug() << request;

    EXPECT_EQ(
        sink.messages(),
        R"({"method":"sign","secret":"<masked>","tx_json":{"Account":"rSomeAccount"}})"
        "\n");
    EXPECT_EQ(request[jss::secret], kSensitive);
}

TEST_F(JournalStreamTest, reply_secret_is_masked)
{
    json::Value reply(json::ValueType::Object);
    reply[jss::master_seed] = json::Value::secret(kSensitive);

    journal.debug() << "Result: " << reply;

    EXPECT_EQ(sink.messages(), "Result: {\"master_seed\":\"<masked>\"}\n");
}

TEST_F(JournalStreamTest, value_in_the_middle_of_a_chain_is_compact_and_masked)
{
    auto const request = markedRequest();

    journal.debug() << "before " << 7 << ' ' << request << " between " << request << " after";

    auto const text = to_string(request);
    EXPECT_EQ(sink.messages(), std::format("before 7 {} between {} after\n", text, text));
    EXPECT_FALSE(sink.messages().contains(kSensitive));
}

TEST_F(JournalStreamTest, value_after_a_manipulator_is_compact)
{
    auto const request = markedRequest();

    journal.debug() << std::boolalpha << true << ' ' << request;

    EXPECT_EQ(sink.messages(), std::format("true {}\n", to_string(request)));
}

TEST_F(JournalStreamTest, compact_wrapper_writes_the_same_line)
{
    auto const text = to_string(markedRequest());

    journal.debug() << json::Compact{markedRequest()};
    journal.debug() << "x " << json::Compact{markedRequest()} << " y";

    EXPECT_EQ(sink.messages(), std::format("{}\nx {} y\n", text, text));
}

TEST_F(JournalStreamTest, value_is_cut_at_the_cap)
{
    json::Value value(json::ValueType::Object);
    value[jss::secret] = kSensitive;
    value["zfiller"] = std::string(2 * Logs::kMaximumMessageCharacters, 'z');
    value["zzztail"] = "PastTheCap";
    json::markSecretMembers(value, json::SecretOrigin::Request);
    auto const expected = std::string{Logs::capped(to_string(value))};
    ASSERT_EQ(expected.size(), Logs::kMaximumMessageCharacters);

    // The value starts the message.
    journal.debug() << value;

    // The value follows other text. The cut applies to the value, not to the message.
    journal.debug() << "request = " << value << " end";

    // A value at the cap is not cut.
    json::Value const exact{std::string(Logs::kMaximumMessageCharacters - 2, 'x')};
    journal.debug() << exact;

    EXPECT_EQ(
        sink.messages(),
        std::format("{}\nrequest = {} end\n{}\n", expected, expected, to_string(exact)));
}

namespace {

struct JournalStreamWalkTest : ::testing::TestWithParam<Named<json::ValueType>>
{
};

}  // namespace

TEST_P(JournalStreamWalkTest, walk_of_a_value_stops_when_the_writer_is_full)
{
    static constexpr int kChildren = 100'000;
    static constexpr std::size_t kLimit = 100;

    /**
     * A writer that takes kLimit bytes and counts its calls.
     */
    struct CountingWriter
    {
        std::size_t& left;
        std::size_t& calls;

        void
        operator()(void const* /*data*/, std::size_t n) const
        {
            ++calls;
            left -= std::min(n, left);
        }

        [[nodiscard]] bool
        full() const
        {
            return left == 0;
        }
    };

    json::Value value(GetParam().value);
    for (auto i = 0; i < kChildren; ++i)
    {
        if (value.isArray())
        {
            value.append(i);
        }
        else
        {
            value[std::to_string(i)] = i;
        }
    }

    auto left = kLimit;
    std::size_t calls = 0;
    json::detail::writeValue(
        CountingWriter{.left = left, .calls = calls}, value, json::SecretPolicy::Mask);

    // Each call takes one byte or more, so the writer is full after kLimit calls or fewer.
    EXPECT_EQ(left, 0u);
    EXPECT_LE(calls, kLimit + 1);
}

INSTANTIATE_TEST_SUITE_P(
    JournalStream,
    JournalStreamWalkTest,
    ::testing::ValuesIn(kContainers),
    test::CaseName());

TEST_F(JournalStreamTest, inactive_stream_receives_nothing)
{
    sink.threshold(beast::Severity::Error);
    auto const request = markedRequest();

    // The stream itself is not active, so the value is not serialized and the sink receives no
    // message.
    {
        CountingSink counting;
        beast::Journal const inactive{counting};
        inactive.debug() << request;
        inactive.debug() << json::Compact{markedRequest()};
        EXPECT_EQ(counting.count, 0);

        // Text that is not a value reaches the sink, so the count above is not vacuous.
        inactive.debug() << "text";
        EXPECT_EQ(counting.count, 1);
    }

    // JLOG does not evaluate its operands.
    auto evaluated = 0;
    auto const counted = [&evaluated, &request] -> json::Value const& {
        ++evaluated;
        return request;
    };
    JLOG(journal.debug()) << "request = " << counted();
    EXPECT_EQ(evaluated, 0);
    EXPECT_TRUE(sink.messages().empty());

    JLOG(journal.error()) << "request = " << counted();
    EXPECT_EQ(evaluated, 1);
    EXPECT_EQ(sink.messages(), std::format("request = {}\n", to_string(request)));
}

}  // namespace xrpl
