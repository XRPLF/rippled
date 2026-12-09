#include <tools/validator-keys/ShrincsState.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/strHex.h>

#include <gtest/gtest.h>
#include <sys/file.h>

#include <Fixtures.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::tools::test {

namespace {

// An unbalanced tree of depth 1: two leaves, so a budget of 2.
constexpr ShrincsStructure kTwoCounters{0x00, 0x01};
constexpr ShrincsStructure kMaster{0x00, 0x1F};

// Files xrpld-publisher's src/shrincs_state.rs writes for the key 11...11 (48
// bytes); the checksums were computed apart from the tool, with Python's
// hashlib, by the publisher's format.
constexpr char const* kPublisherFileAt0 =
    "public_key=111111111111111111111111111111111111111111111111111111111111111111111111111111"
    "111111111111111111\nstructure=001F\nnext_counter=0\nexhausted=false\n"
    "sha256=A3D2AFFEB02CAA4981F8D7D8D4BBA5ACA66F74C5448968670987D7DD2CC773C5\n";
constexpr char const* kPublisherFileAt31 =
    "public_key=111111111111111111111111111111111111111111111111111111111111111111111111111111"
    "111111111111111111\nstructure=001F\nnext_counter=31\nexhausted=false\n"
    "sha256=436E54A9C0F266EF5052567F0452559621D6F1F9C99ED1DF0767BFE59197B4C8\n";
// An unbalanced tree of depth 1 at counter 2, its budget, without the exhausted flag.
constexpr char const* kPastBudgetFile =
    "public_key=111111111111111111111111111111111111111111111111111111111111111111111111111111"
    "111111111111111111\nstructure=0001\nnext_counter=2\nexhausted=false\n"
    "sha256=24F5AB108651B9568955590F32912C000CDCBCFEB7E9536131E2A63217199AD7\n";

ShrincsKey
keyOf(std::uint8_t byte)
{
    ShrincsKey key{};
    key.fill(byte);
    return key;
}

std::string
why(ShrincsLease const& lease)
{
    return lease.describe(0);
}

struct ShrincsStateTest : ::testing::Test
{
    TempDir temp;
    std::filesystem::path dir = std::filesystem::path(temp.path()) / "state";

    void
    SetUp() override
    {
        std::filesystem::create_directories(dir);
    }

    [[nodiscard]] std::filesystem::path
    fileOf(ShrincsKey const& key) const
    {
        return dir / strHex(key.begin(), key.end());
    }
};

}  // namespace

TEST_F(ShrincsStateTest, the_file_is_the_publishers_format)
{
    auto const key = keyOf(0x11);
    createShrincsCounter(dir, key, kMaster);
    EXPECT_EQ(readFile(fileOf(key)), kPublisherFileAt0);
    EXPECT_EQ(
        std::filesystem::status(fileOf(key)).permissions(),
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);

    // A file the publisher wrote at counter 31 gives counter 31, the last of
    // 32, and the exhausted flag is on disk before the signer gets it
    writeFile(fileOf(key), kPublisherFileAt31);
    {
        auto const lease = takeShrincsCounter(dir, key, kMaster);
        EXPECT_EQ(lease.counter(), std::optional<std::uint64_t>{31});
        auto const text = readFile(fileOf(key));
        EXPECT_NE(text.find("next_counter=32\nexhausted=true\n"), std::string::npos) << text;
    }
    auto const after = takeShrincsCounter(dir, key, kMaster);
    EXPECT_FALSE(after.counter());
    EXPECT_NE(why(after).find("every counter"), std::string::npos) << why(after);
}

TEST_F(ShrincsStateTest, counters_count_up_and_the_successor_is_on_disk_first)
{
    auto const key = keyOf(0x22);
    createShrincsCounter(dir, key, kMaster);
    for (std::uint64_t expected = 0; expected < 3; ++expected)
    {
        auto const lease = takeShrincsCounter(dir, key, kMaster);
        EXPECT_EQ(lease.counter(), std::optional{expected});
        EXPECT_EQ(lease.describe(32), "stateful, counter " + std::to_string(expected) + " of 32");
        // While the signer holds the counter, the file already has its successor
        auto const text = readFile(fileOf(key));
        EXPECT_NE(
            text.find("next_counter=" + std::to_string(expected + 1) + "\nexhausted=false\n"),
            std::string::npos)
            << text;
    }
    EXPECT_FALSE(
        std::filesystem::exists(std::filesystem::path(fileOf(key)).replace_extension("tmp")));
}

TEST_F(ShrincsStateTest, the_exhausted_flag_is_written_before_the_last_counter_is_used)
{
    auto const key = keyOf(0x33);
    createShrincsCounter(dir, key, kTwoCounters);
    EXPECT_EQ(
        takeShrincsCounter(dir, key, kTwoCounters).counter(), std::optional<std::uint64_t>{0});
    EXPECT_NE(readFile(fileOf(key)).find("exhausted=false"), std::string::npos);
    EXPECT_EQ(
        takeShrincsCounter(dir, key, kTwoCounters).counter(), std::optional<std::uint64_t>{1});
    EXPECT_NE(readFile(fileOf(key)).find("next_counter=2\nexhausted=true"), std::string::npos);

    // Exhausted: the store refuses a counter, every time
    for (int i = 0; i < 2; ++i)
    {
        auto const lease = takeShrincsCounter(dir, key, kTwoCounters);
        EXPECT_FALSE(lease.counter());
        EXPECT_NE(why(lease).find("every counter"), std::string::npos) << why(lease);
    }
}

TEST_F(ShrincsStateTest, a_counter_past_the_budget_is_stateless)
{
    // The flag off but the counter at the budget: the counter alone refuses
    auto const key = keyOf(0x11);
    writeFile(fileOf(key), kPastBudgetFile);
    auto const lease = takeShrincsCounter(dir, key, kTwoCounters);
    EXPECT_FALSE(lease.counter());
    EXPECT_NE(why(lease).find("past the budget of 2"), std::string::npos) << why(lease);
    EXPECT_EQ(readFile(fileOf(key)), kPastBudgetFile);
}

TEST_F(ShrincsStateTest, no_file_is_stateless_and_makes_none)
{
    auto const key = keyOf(0x44);
    auto const lease = takeShrincsCounter(dir, key, kMaster);
    EXPECT_FALSE(lease.counter());
    EXPECT_NE(why(lease).find("no counter file"), std::string::npos) << why(lease);
    EXPECT_FALSE(std::filesystem::exists(fileOf(key)));

    auto const noDir = takeShrincsCounter(dir / "missing", key, kMaster);
    EXPECT_FALSE(noDir.counter());
    EXPECT_NE(why(noDir).find("no counter directory"), std::string::npos) << why(noDir);
}

TEST_F(ShrincsStateTest, an_edited_counter_fails_the_checksum)
{
    auto const key = keyOf(0x11);
    createShrincsCounter(dir, key, kMaster);
    auto text = readFile(fileOf(key));
    text.replace(text.find("next_counter=0"), 14, "next_counter=1");
    writeFile(fileOf(key), text);
    auto const lease = takeShrincsCounter(dir, key, kMaster);
    EXPECT_FALSE(lease.counter());
    EXPECT_NE(why(lease).find("checksum"), std::string::npos) << why(lease);
    // The file is left as found
    EXPECT_EQ(readFile(fileOf(key)), text);
}

TEST_F(ShrincsStateTest, a_file_of_another_key_or_tree_is_stateless)
{
    auto const key = keyOf(0x55);
    auto const other = keyOf(0x66);
    createShrincsCounter(dir, other, kTwoCounters);
    std::filesystem::copy_file(fileOf(other), fileOf(key));
    {
        // A refused lease holds the lock too, until it ends
        auto const lease = takeShrincsCounter(dir, key, kTwoCounters);
        EXPECT_FALSE(lease.counter());
        EXPECT_NE(why(lease).find("another public key"), std::string::npos) << why(lease);
    }

    auto const shape = takeShrincsCounter(dir, other, kMaster);
    EXPECT_FALSE(shape.counter());
    EXPECT_NE(why(shape).find("another tree shape"), std::string::npos) << why(shape);
}

TEST_F(ShrincsStateTest, a_held_lock_is_stateless_until_the_lease_ends)
{
    auto const key = keyOf(0x77);
    createShrincsCounter(dir, key, kMaster);
    {
        auto const first = takeShrincsCounter(dir, key, kMaster);
        EXPECT_EQ(first.counter(), std::optional<std::uint64_t>{0});
        auto const second = takeShrincsCounter(dir, key, kMaster);
        EXPECT_FALSE(second.counter());
        EXPECT_NE(why(second).find("holds the lock"), std::string::npos) << why(second);
    }
    // A lock another program holds, as xrpld-publisher's File::try_lock takes it
    int const fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0);
    EXPECT_FALSE(takeShrincsCounter(dir, key, kMaster).counter());
    ::close(fd);
    EXPECT_EQ(takeShrincsCounter(dir, key, kMaster).counter(), std::optional<std::uint64_t>{1});
}

TEST_F(ShrincsStateTest, create_never_replaces_a_counter_file)
{
    auto const key = keyOf(0x88);
    createShrincsCounter(dir, key, kMaster);
    EXPECT_EQ(takeShrincsCounter(dir, key, kMaster).counter(), std::optional<std::uint64_t>{0});
    EXPECT_NE(errorOf([&] { createShrincsCounter(dir, key, kMaster); }), "");
    EXPECT_NE(readFile(fileOf(key)).find("next_counter=1\n"), std::string::npos);
}

TEST_F(ShrincsStateTest, budgets)
{
    EXPECT_EQ(shrincsBudget(kMaster), 32u);
    EXPECT_EQ(shrincsBudget(ShrincsStructure{0x00, 0x00}), 0u);
    EXPECT_EQ(shrincsBudget(ShrincsStructure{0x01, 0x0A}), 1024u);
    EXPECT_EQ(
        shrincsBudget(ShrincsStructure{0x01, 0x40}), std::numeric_limits<std::uint64_t>::max());
}

TEST_F(ShrincsStateTest, the_real_directory_is_excluded_from_time_machine_and_checked)
{
    auto const real = dir / "real";
    std::vector<std::string> calls;
    auto const excluded = [&calls](std::vector<std::string> const& args) {
        calls.push_back(args[0] + " " + args[1]);
        return "[Excluded]  " + args[1] + "\n";
    };
    EXPECT_TRUE(prepareShrincsStateDir(real, real, excluded));
    EXPECT_EQ(
        calls,
        (std::vector<std::string>{"addexclusion " + real.string(), "isexcluded " + real.string()}));
    EXPECT_TRUE(std::filesystem::is_directory(real));
    EXPECT_EQ(std::filesystem::status(real).permissions(), std::filesystem::perms::owner_all);

    auto const included = [](std::vector<std::string> const& args) {
        return "[Included]  " + args[1] + "\n";
    };
    EXPECT_NE(
        errorOf([&] {
            prepareShrincsStateDir(real, real, included);
        }).find("not excluded from Time Machine"),
        std::string::npos);
}

TEST_F(ShrincsStateTest, another_directory_is_never_passed_to_tmutil)
{
    bool called = false;
    auto const tmutil = [&called](std::vector<std::string> const&) {
        called = true;
        return std::string();
    };
    auto const other = dir / "test-state";
    EXPECT_FALSE(prepareShrincsStateDir(other, "/nonexistent/real", tmutil));
    EXPECT_FALSE(called);
    EXPECT_TRUE(std::filesystem::is_directory(other));
}

}  // namespace xrpl::tools::test
