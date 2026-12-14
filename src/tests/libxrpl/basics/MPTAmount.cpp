#include <xrpl/protocol/MPTAmount.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Rules.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace xrpl {

namespace {

constexpr auto kMaxMpt = std::numeric_limits<MPTAmount::value_type>::max();
constexpr auto kMinMpt = std::numeric_limits<MPTAmount::value_type>::min();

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

namespace {

Rules
makeMulRatioRules(bool withFix)
{
    // Rules keeps a reference to its presets, so they must outlive it.
    static std::unordered_set<uint256, beast::Uhash<>> const kWithFix{fixLendingProtocolV1_2};
    static std::unordered_set<uint256, beast::Uhash<>> const kWithoutFix;
    return Rules{withFix ? kWithFix : kWithoutFix};
}

// -67'280'421'310'721 * 274'177 is -(2^64 + 1), so with a denominator of 2 the
// exact result is half a unit below the minimum.
constexpr MPTAmount kHalfBelowMinDividend{-67'280'421'310'721LL};
constexpr std::uint32_t kHalfBelowMinNum = 274'177;

void
expectMulRatioBelowMinimumThrows()
{
    EXPECT_THROW(
        (void)mulRatio(MPTAmount{-1'087'822'186'689'188LL}, 477'618, 56, true),
        std::overflow_error);
    EXPECT_THROW((void)mulRatio(MPTAmount{kMinMpt}, 2, 1, true), std::overflow_error);
    EXPECT_THROW((void)mulRatio(MPTAmount{kMinMpt + 1}, 2, 1, false), std::overflow_error);
    EXPECT_THROW(
        (void)mulRatio(MPTAmount{kMinMpt}, std::numeric_limits<std::uint32_t>::max(), 1, false),
        std::overflow_error);
    // The largest negative balance at the largest transfer rate
    EXPECT_THROW(
        (void)mulRatio(MPTAmount{-kMaxMpt}, 1'500'000'000, 1'000'000'000, true),
        std::overflow_error);
    // One below the minimum, reached only by rounding down
    EXPECT_THROW(
        (void)mulRatio(kHalfBelowMinDividend, kHalfBelowMinNum, 2, false), std::overflow_error);

    EXPECT_FALSE(tryMulRatio(MPTAmount{kMinMpt}, 2, 1, true));
}

void
expectMulRatioBoundariesDoNotThrow()
{
    MPTAmount const max(kMaxMpt);
    MPTAmount const min(kMinMpt);
    constexpr auto kMaxUInt32 = std::numeric_limits<std::uint32_t>::max();

    EXPECT_EQ(mulRatio(min, 1, 1, false), min);
    EXPECT_EQ(mulRatio(min, kMaxUInt32, kMaxUInt32, false), min);
    EXPECT_EQ(mulRatio(MPTAmount{kMinMpt / 2}, 2, 1, false), min);
    // Half a unit below the minimum rounds up to it
    EXPECT_EQ(mulRatio(kHalfBelowMinDividend, kHalfBelowMinNum, 2, true), min);
    EXPECT_EQ(tryMulRatio(min, 1, 1, false), min);

    EXPECT_EQ(mulRatio(max, 1, 1, true), max);
    EXPECT_EQ(mulRatio(max, kMaxUInt32, kMaxUInt32, true), max);
    EXPECT_EQ(mulRatio(MPTAmount{-1}, 1, kMaxUInt32, false), MPTAmount{-1});
    EXPECT_EQ(mulRatio(MPTAmount{-1}, 1, kMaxUInt32, true), MPTAmount{0});

    // A result above the maximum throws with or without the amendment
    EXPECT_THROW((void)mulRatio(max, 2, 1, true), std::overflow_error);
    EXPECT_FALSE(tryMulRatio(max, 2, 1, true));
    EXPECT_THROW((void)mulRatio(max, 1, 0, true), std::runtime_error);
}

}  // namespace

TEST(MPTAmountTest, mul_ratio_below_minimum_throws_with_fix)
{
    CurrentTransactionRulesGuard const rg(makeMulRatioRules(true));
    expectMulRatioBelowMinimumThrows();
    expectMulRatioBoundariesDoNotThrow();
}

// With no rules set (RPC, pathfinding) mulRatio throws as if the amendment
// were enabled.
TEST(MPTAmountTest, mul_ratio_below_minimum_throws_without_rules)
{
    ASSERT_FALSE(getCurrentTransactionRules());
    expectMulRatioBelowMinimumThrows();
    expectMulRatioBoundariesDoNotThrow();
}

// Without the amendment a result below the minimum is returned as the minimum.
TEST(MPTAmountTest, mul_ratio_below_minimum_saturates_without_fix)
{
    CurrentTransactionRulesGuard const rg(makeMulRatioRules(false));
    MPTAmount const min(kMinMpt);

    EXPECT_EQ(mulRatio(MPTAmount{-1'087'822'186'689'188LL}, 477'618, 56, true), min);
    EXPECT_EQ(mulRatio(min, 2, 1, true), min);
    EXPECT_EQ(mulRatio(kHalfBelowMinDividend, kHalfBelowMinNum, 2, false), min);
    EXPECT_EQ(tryMulRatio(min, 2, 1, true), min);
    expectMulRatioBoundariesDoNotThrow();
}

}  // namespace xrpl
