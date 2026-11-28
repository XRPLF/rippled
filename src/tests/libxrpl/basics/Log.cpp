#include <xrpl/basics/Log.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/utility/Journal.h>

#include <gtest/gtest.h>
#include <helpers/Named.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace xrpl {

namespace {

/**
 * Writes @p text through a Logs object and returns what its file then holds.
 *
 * @param text The message to log.
 * @return The formatted line, as the log file received it, with the line
 *         feed at its end.
 */
std::string
logged(std::string const& text)
{
    auto const path = uniqueRandomPath(std::filesystem::temp_directory_path(), "xrpl-log-");
    std::string line;
    {
        Logs logs{beast::Severity::Trace};
        logs.silent(true);
        if (!logs.open(path))
        {
            ADD_FAILURE() << "The log file did not open: " << path;
            return {};
        }
        logs.write(beast::Severity::Info, "Test", text, false);

        std::ifstream input{path};
        line.assign(std::istreambuf_iterator<char>{input}, {});
    }
    std::filesystem::remove(path);
    return line;
}

/**
 * A message whose size is the limit of a log line plus some bytes.
 */
struct CutCase
{
    std::size_t extra;     // The number of bytes above the limit.
    std::string_view end;  // The end of the line in the file.
};

constexpr auto kCutCases = std::to_array<test::Named<CutCase>>({
    {.value = {.extra = 0, .end = "xxx\n"}, .name = "at_the_limit"},
    {.value = {.extra = 1, .end = "x...\n"}, .name = "one_byte_above_the_limit"},
    {
        .value = {.extra = 10 * Logs::kMaximumMessageCharacters, .end = "x...\n"},
        .name = "far_above_the_limit",
    },
});

}  // namespace

TEST(Log, line_has_the_partition_the_severity_and_the_message)
{
    auto const line = logged("a message");
    EXPECT_TRUE(line.ends_with(" Test:NFO a message\n")) << line;
}

struct LogCutTest : ::testing::TestWithParam<test::Named<CutCase>>
{
};

TEST_P(LogCutTest, line_is_cut_only_above_the_limit)
{
    // The time, the partition and the severity are in front of the message.
    auto const prefix = logged("").size() - 1;
    ASSERT_LT(prefix, Logs::kMaximumMessageCharacters);

    auto const& testCase = GetParam().value;
    auto const line =
        logged(std::string(Logs::kMaximumMessageCharacters - prefix + testCase.extra, 'x'));
    EXPECT_EQ(line.size(), Logs::kMaximumMessageCharacters + 1);
    EXPECT_TRUE(line.ends_with(testCase.end)) << line;
}

INSTANTIATE_TEST_SUITE_P(Log, LogCutTest, ::testing::ValuesIn(kCutCases), test::CaseName());

TEST(Log, capped_text_above_the_limit_is_logged_with_an_ellipsis)
{
    std::string const longer(2 * Logs::kMaximumMessageCharacters, 'x');
    auto const capped = Logs::capped(longer);
    ASSERT_EQ(capped.size(), Logs::kMaximumMessageCharacters);

    // The time, the partition and the severity are in front of the text, so the line is above
    // the limit.
    auto const line = logged(std::string{capped});
    EXPECT_EQ(line.size(), Logs::kMaximumMessageCharacters + 1);
    EXPECT_TRUE(line.ends_with("x...\n"));
}

}  // namespace xrpl
