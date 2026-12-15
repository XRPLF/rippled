#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/container/aged_unordered_map.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <utility>

namespace beast {

namespace {

using Clock = ManualClock<std::chrono::steady_clock>;
using Map = AgedUnorderedMap<std::size_t, std::size_t>;

// More elements than a new container has buckets.
constexpr std::size_t kMany = 10'000;

/**
 * Insert the keys [0, count) into a map, each with its key as the value.
 *
 * @param map The map to fill.
 * @param count The number of keys.
 */
void
fill(Map& map, std::size_t count)
{
    for (auto i = 0uz; i < count; ++i)
        map.emplace(i, i);
}

/**
 * Check that a map has exactly the keys [0, count), each with its key as the value.
 *
 * @param map The map to check.
 * @param count The number of keys.
 */
void
expectFilled(Map const& map, std::size_t count)
{
    ASSERT_EQ(map.size(), count);
    for (auto i = 0uz; i < count; ++i)
    {
        auto const iter = map.find(i);
        ASSERT_NE(iter, map.end()) << i;
        EXPECT_EQ(iter->second, i);
    }
}

}  // namespace

TEST(AgedUnorderedContainer, clear_keeps_the_container_usable)
{
    Clock clock;
    Map map(clock);
    fill(map, kMany);

    map.clear();
    EXPECT_TRUE(map.empty());

    fill(map, kMany / 2);
    expectFilled(map, kMany / 2);
}

TEST(AgedUnorderedContainer, copy_assignment_to_a_container_with_more_buckets)
{
    Clock clock;
    Map target(clock);
    fill(target, kMany);
    Map source(clock);
    fill(source, 1);

    target = source;
    expectFilled(target, 1);
    expectFilled(source, 1);

    fill(target, kMany / 2);
    expectFilled(target, kMany / 2);
}

TEST(AgedUnorderedContainer, move_assignment_to_a_container_with_more_buckets)
{
    Clock clock;
    Map target(clock);
    fill(target, kMany);
    Map source(clock);
    fill(source, 1);

    target = std::move(source);
    expectFilled(target, 1);

    fill(target, kMany / 2);
    expectFilled(target, kMany / 2);
}

}  // namespace beast
