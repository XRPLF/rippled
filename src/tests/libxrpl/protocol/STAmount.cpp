#include <xrpl/protocol/STAmount.h>

#include <xrpl/basics/Number.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>

using namespace xrpl;

namespace {

// A 25% transfer fee.
constexpr std::uint32_t kTransferRate125 = 1'250'000'000;

AccountID const kUsdIssuer{1};

}  // namespace

TEST(STAmount, mul_ratio_iou)
{
    Issue const usd{toCurrency("USD"), kUsdIssuer};

    EXPECT_EQ(
        mulRatio(STAmount{usd, 100}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Downward),
        STAmount(usd, 80));
    EXPECT_EQ(
        mulRatio(STAmount{usd, 80}, kTransferRate125, QUALITY_ONE, Number::RoundingMode::Upward),
        STAmount(usd, 100));

    // 1 / 1.7 does not fit in a 16-digit mantissa, so the rounding direction
    // decides the last digit.
    STAmount const one{usd, 1};
    EXPECT_LT(
        mulRatio(one, QUALITY_ONE, 1'700'000'000, Number::RoundingMode::Downward),
        mulRatio(one, QUALITY_ONE, 1'700'000'000, Number::RoundingMode::Upward));

    STAmount const full{usd, std::uint64_t{9'999'999'999'999'999}, -5};
    EXPECT_EQ(mulRatio(full, QUALITY_ONE, QUALITY_ONE, Number::RoundingMode::Downward), full);
}

TEST(STAmount, mul_ratio_mpt)
{
    MPTIssue const mpt{makeMptID(1, kUsdIssuer)};

    EXPECT_EQ(
        mulRatio(STAmount{mpt, 31}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Downward),
        STAmount(mpt, 24));
    EXPECT_EQ(
        mulRatio(STAmount{mpt, 31}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Upward),
        STAmount(mpt, 25));
    EXPECT_EQ(
        mulRatio(STAmount{mpt, 1}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Downward),
        STAmount(mpt));
    EXPECT_EQ(
        mulRatio(STAmount{mpt, 1}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Upward),
        STAmount(mpt, 1));

    STAmount const max{mpt, kMaxMpTokenAmount};
    EXPECT_EQ(mulRatio(max, QUALITY_ONE, QUALITY_ONE, Number::RoundingMode::Downward), max);
    EXPECT_NO_THROW(
        (void)mulRatio(max, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Downward));
    EXPECT_THROW(
        (void)mulRatio(max, kTransferRate125, QUALITY_ONE, Number::RoundingMode::Upward),
        std::overflow_error);
}

TEST(STAmount, mul_ratio_xrp)
{
    EXPECT_EQ(
        mulRatio(
            STAmount{XRPAmount{31}}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Downward),
        STAmount{XRPAmount{24}});
    EXPECT_EQ(
        mulRatio(
            STAmount{XRPAmount{31}}, QUALITY_ONE, kTransferRate125, Number::RoundingMode::Upward),
        STAmount{XRPAmount{25}});
}

TEST(STAmount, try_get_rate)
{
    Issue const usd{toCurrency("USD"), kUsdIssuer};
    Issue const eur{toCurrency("EUR"), kUsdIssuer};

    // 1e18 USD for 1e-79 EUR is a rate of 1e97, past the STAmount range.
    STAmount const in{usd, 1, 18};
    STAmount const out{eur, 1, -79};
    EXPECT_EQ(tryGetRate(out, in), std::nullopt);
    EXPECT_EQ(getRate(out, in), 0);

    // The inverse rate underflows to 0, the best rate, in both functions.
    EXPECT_EQ(tryGetRate(in, out), 0);
    EXPECT_EQ(getRate(in, out), 0);

    // An ordinary rate and the two zero cases match getRate().
    STAmount const eur100{eur, 100};
    STAmount const usd100{usd, 100};
    EXPECT_EQ(tryGetRate(eur100, usd100), getRate(eur100, usd100));
    EXPECT_EQ(tryGetRate(STAmount{eur, 0}, in), 0);
    EXPECT_EQ(tryGetRate(out, STAmount{usd, 0}), 0);
}

TEST(STAmount, negative_integer_keeps_its_magnitude)
{
    constexpr auto kLowest = std::numeric_limits<std::int64_t>::min();
    // The magnitude of the lowest value does not fit in the signed type.
    constexpr auto kLowestMagnitude = std::uint64_t{1} << 63;

    auto const expectMagnitude = [](std::int64_t value, std::uint64_t magnitude) {
        STAmount const amount{sfAmount, value};
        EXPECT_TRUE(amount.negative()) << value;
        EXPECT_EQ(amount.mantissa(), magnitude) << value;
    };
    expectMagnitude(-1, 1);
    expectMagnitude(-1'234'567'890'123, 1'234'567'890'123);
    expectMagnitude(kLowest + 1, kLowestMagnitude - 1);
    expectMagnitude(kLowest, kLowestMagnitude);
}
