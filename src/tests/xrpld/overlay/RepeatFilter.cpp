#include <xrpld/overlay/detail/RepeatFilter.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <set>

namespace xrpl {

TEST(RepeatFilter, nothing_is_repeated_before_any_key_is_seen)
{
    auto const repeats = RepeatFilter<std::uint32_t>{};
    EXPECT_FALSE(repeats.hasRepeats());
}

TEST(RepeatFilter, distinct_keys_are_each_a_first_occurrence)
{
    auto repeats = RepeatFilter<std::uint32_t>{3};
    EXPECT_TRUE(repeats.insert(1));
    EXPECT_TRUE(repeats.insert(2));
    EXPECT_TRUE(repeats.insert(3));
    EXPECT_FALSE(repeats.hasRepeats());
}

TEST(RepeatFilter, a_key_seen_again_is_a_repeat_and_is_remembered)
{
    auto repeats = RepeatFilter<std::uint32_t>{};
    EXPECT_TRUE(repeats.insert(1));
    EXPECT_FALSE(repeats.insert(1));
    EXPECT_TRUE(repeats.hasRepeats());

    // A later new key is still a first occurrence, and the repeat stays remembered.
    EXPECT_TRUE(repeats.insert(2));
    EXPECT_TRUE(repeats.hasRepeats());
}

TEST(RepeatFilter, a_key_repeated_many_times_is_a_first_occurrence_once)
{
    auto repeats = RepeatFilter<std::uint32_t>{};
    auto firsts = std::uint32_t{};
    for (std::uint32_t i{}; i < 5; ++i)
    {
        if (repeats.insert(7))
            ++firsts;
    }
    EXPECT_EQ(firsts, 1u);
    EXPECT_TRUE(repeats.hasRepeats());
}

TEST(RepeatFilter, an_ordered_set_without_reserve_works_the_same)
{
    auto repeats = RepeatFilter<std::uint32_t, std::set<std::uint32_t>>{4};
    EXPECT_TRUE(repeats.insert(2));
    EXPECT_TRUE(repeats.insert(1));
    EXPECT_FALSE(repeats.hasRepeats());
    EXPECT_FALSE(repeats.insert(2));
    EXPECT_TRUE(repeats.hasRepeats());
}

}  // namespace xrpl
