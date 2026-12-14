#include <xrpl/protocol/MPTAmount.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace xrpl {

namespace {

constexpr auto kMaxMpt = std::numeric_limits<MPTAmount::ValueType>::max();
constexpr auto kMinMpt = std::numeric_limits<MPTAmount::ValueType>::min();

Rules
makeRules(bool withFix)
{
    // Rules keeps a reference to its presets, so they must outlive it.
    static std::unordered_set<uint256, beast::Uhash<>> const kWithFix{fixCleanup3_5_0};
    static std::unordered_set<uint256, beast::Uhash<>> const kWithoutFix;
    return Rules{withFix ? kWithFix : kWithoutFix};
}

void
expectBoundariesDoNotThrow()
{
    MPTAmount const max(kMaxMpt);
    MPTAmount const min(kMinMpt);

    EXPECT_EQ(MPTAmount(kMaxMpt - 1) + MPTAmount(1), max);
    EXPECT_EQ(MPTAmount(kMinMpt + 1) - MPTAmount(1), min);
    EXPECT_EQ(MPTAmount(kMinMpt + 1) + MPTAmount(-1), min);
    EXPECT_EQ(MPTAmount(kMaxMpt - 1) - MPTAmount(-1), max);
    EXPECT_EQ(max + min, MPTAmount(-1));
    EXPECT_EQ(max - max, MPTAmount(0));
    EXPECT_EQ(min - min, MPTAmount(0));
    EXPECT_EQ(MPTAmount(kMaxMpt / 2) + MPTAmount(kMaxMpt / 2), MPTAmount(kMaxMpt - 1));
}

void
expectOverflowsThrow()
{
    // += and -= leave the lhs unchanged after the throw
    {
        MPTAmount a(kMaxMpt);
        EXPECT_THROW(a += MPTAmount(1), std::overflow_error);
        EXPECT_EQ(a, MPTAmount(kMaxMpt));

        MPTAmount b(kMinMpt);
        EXPECT_THROW(b += MPTAmount(-1), std::overflow_error);
        EXPECT_EQ(b, MPTAmount(kMinMpt));

        MPTAmount c(kMinMpt);
        EXPECT_THROW(c -= MPTAmount(1), std::overflow_error);
        EXPECT_EQ(c, MPTAmount(kMinMpt));

        MPTAmount d(kMaxMpt);
        EXPECT_THROW(d -= MPTAmount(-1), std::overflow_error);
        EXPECT_EQ(d, MPTAmount(kMaxMpt));
    }

    // Binary + and - are built from the compound operators
    {
        // Two amounts that are each a legal MPT balance
        MPTAmount const half((kMaxMpt / 2) + 1);
        EXPECT_THROW((void)(half + half), std::overflow_error);

        MPTAmount const max(kMaxMpt);
        MPTAmount const negMax = MPTAmount(0) - max;
        EXPECT_THROW((void)(negMax - max), std::overflow_error);
    }
}

}  // namespace

TEST(MPTAmountTest, overflow_throws_with_fix)
{
    CurrentTransactionRulesGuard const rg(makeRules(true));
    expectOverflowsThrow();
    expectBoundariesDoNotThrow();
}

// With no rules set (RPC, pathfinding) the operators throw as if the
// amendment were enabled.
TEST(MPTAmountTest, overflow_throws_without_rules)
{
    ASSERT_FALSE(getCurrentTransactionRules());
    expectOverflowsThrow();
    expectBoundariesDoNotThrow();
}

// Without the amendment an overflow keeps the legacy signed arithmetic, which
// is undefined behavior, so only results that do not overflow are checked.
TEST(MPTAmountTest, boundaries_without_fix)
{
    CurrentTransactionRulesGuard const rg(makeRules(false));
    expectBoundariesDoNotThrow();
}

TEST(MPTAmountTest, mul_ratio_throws_above_the_maximum)
{
    MPTAmount const big(5'000'000'000'000'000'000);
    EXPECT_THAT(
        [&] { (void)mulRatio(big, 2, 1, true); },
        ::testing::ThrowsMessage<std::overflow_error>("MPT mulRatio overflow"));
    EXPECT_FALSE(tryMulRatio(big, 2, 1, true));
}

TEST(MPTAmountTest, mul_ratio_throws_below_the_minimum)
{
    MPTAmount const bigNeg(-5'000'000'000'000'000'000);
    EXPECT_THAT(
        [&] { (void)mulRatio(bigNeg, 2, 1, true); },
        ::testing::ThrowsMessage<std::overflow_error>("MPT mulRatio underflow"));
    EXPECT_THROW((void)mulRatio(bigNeg, 2, 1, false), std::overflow_error);
    EXPECT_FALSE(tryMulRatio(bigNeg, 2, 1, true));
}

TEST(MPTAmountTest, mul_ratio_keeps_the_extremes)
{
    EXPECT_EQ(mulRatio(MPTAmount(kMaxMpt), 1, 1, true), MPTAmount(kMaxMpt));
    EXPECT_EQ(mulRatio(MPTAmount(kMinMpt), 1, 1, false), MPTAmount(kMinMpt));
    EXPECT_EQ(tryMulRatio(MPTAmount(kMinMpt), 3, 3, false), MPTAmount(kMinMpt));
}

// Times 5/4 this truncates to the minimum with a remainder, so rounding down
// is the only step that leaves the range.
TEST(MPTAmountTest, mul_ratio_throws_when_rounding_down_leaves_the_range)
{
    MPTAmount const amt(-7'378'697'629'483'820'647);
    EXPECT_EQ(mulRatio(amt, 5, 4, true), MPTAmount(kMinMpt));
    EXPECT_THROW((void)mulRatio(amt, 5, 4, false), std::overflow_error);
    EXPECT_FALSE(tryMulRatio(amt, 5, 4, false));
}

}  // namespace xrpl
