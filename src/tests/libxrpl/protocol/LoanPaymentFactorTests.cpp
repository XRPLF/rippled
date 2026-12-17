#include <xrpl/basics/Number.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

using Int = boost::multiprecision::cpp_int;
using detail::computePowerMinusOneExact;

// Independent reference for (1 + r)^n - 1, rounded to nearest at 19 digits.
// Plain square-and-multiply on 2^-640 fixed point, subtract 1 at the end, then
// a decimal string conversion. The truncation error is far below 10^-19
// relative for every case the tests use.
Number
referencePowerMinusOne(Number const& r, std::uint32_t n)
{
    namespace mp = boost::multiprecision;
    constexpr int kBits = 640;
    Int const one = Int{1} << kBits;
    Int const ten{10};

    auto const m = static_cast<std::uint64_t>(r.mantissa());
    int const e = r.exponent();
    Int const rate =
        e >= 0 ? (Int{m} * mp::pow(ten, e)) << kBits : (Int{m} << kBits) / mp::pow(ten, -e);

    Int result = one;
    Int base = one + rate;
    for (std::uint32_t k = n; k != 0; k >>= 1)
    {
        if ((k & 1U) != 0)
            result = (result * base) >> kBits;
        base = (base * base) >> kBits;
    }
    Int const f = result - one;

    // value = f / 2^640 = digits / 10^kDecimals
    constexpr int kDecimals = 500;
    Int const scaled = (f * mp::pow(ten, kDecimals)) >> kBits;
    std::string const digits = scaled.str();
    // Above kMaxRep a Number mantissa is a multiple of 10, so between kMaxRep
    // and kMaxRepUp the neighbors are those two, with the midpoint at
    // kMaxRep + 1.5.
    Int const leading{digits.substr(0, 19)};
    if (leading >= Int{Number::kMaxRep} && leading < Int{Number::kMaxRepUp})
    {
        int const x = static_cast<int>(digits.size()) - 19 - kDecimals;
        bool const nearerUp = leading > Int{Number::kMaxRep + 1} ||
            (leading == Int{Number::kMaxRep + 1} && digits.size() > 19 && digits[19] >= '5');
        if (nearerUp)
            return Number{static_cast<std::int64_t>(Number::kMaxRepUp / 10), x + 1};
        return Number{static_cast<std::int64_t>(Number::kMaxRep), x};
    }
    // Otherwise a value whose 19 leading digits exceed kMaxRep is rounded once
    // to 18 digits.
    int const keep = leading > Int{Number::kMaxRep} ? 18 : 19;
    Int q{digits.substr(0, keep)};
    std::string const rest = digits.substr(keep);
    bool up = !rest.empty() && rest[0] >= '5';
    if (up && rest[0] == '5' &&
        std::all_of(rest.begin() + 1, rest.end(), [](char c) { return c == '0'; }))
        up = (q % 2) != 0;
    if (up)
        ++q;
    int const x = static_cast<int>(digits.size()) - keep - kDecimals;
    return Number{q.convert_to<std::int64_t>(), x};
}

// Exponents for the accuracy sweep: small values, 2^k - 1, 2^k and
// 2^k + 1 up to 2^32, and maxCount. Callers skip counts whose
// r * n is out of range.
std::vector<std::uint32_t>
sampleCounts(std::uint32_t maxCount)
{
    std::vector<std::uint32_t> counts{1, 2, 3, 4, 5, 6, 7, 10, 12, 30, 100, 360, 1'200};
    for (int k = 3; k < 32; ++k)
    {
        std::uint64_t const p = std::uint64_t{1} << k;
        counts.emplace_back(static_cast<std::uint32_t>(p - 1));
        counts.emplace_back(static_cast<std::uint32_t>(p));
        counts.emplace_back(static_cast<std::uint32_t>(p + 1));
    }
    counts.emplace_back(maxCount);
    std::ranges::sort(counts);
    counts.erase(std::ranges::unique(counts).begin(), counts.end());
    return counts;
}

// A yearly rate in tenths of a basis point, accrued over the given seconds.
// The main caller, the loan amortization factor, passes rates like these.
Number
rateOver(std::uint32_t yearlyTenthBips, std::uint32_t seconds)
{
    constexpr std::uint32_t kSecondsInYear = 365 * 24 * 60 * 60;
    return Number{seconds} * yearlyTenthBips / 100'000 / kSecondsInYear;
}

// The largest exponent the loan code passes: the number of 60-second periods
// in 2^32 seconds.
constexpr std::uint32_t kMaxCount = 4'294'967'295U / 60;

}  // namespace

TEST(LoanPaymentFactor, matches_the_exact_value_rounded_to_nearest)
{
    std::vector<Number> rates;
    for (int exp = -15; exp <= -1; ++exp)
    {
        for (int const mant : {1, 2, 3, 5, 7})
            rates.emplace_back(mant, exp);
    }
    rates.emplace_back(1);
    // Rates whose old closed form kept only about 10 digits.
    rates.emplace_back(rateOver(6, 60));
    rates.emplace_back(rateOver(60, 60));
    // Fastest accrual: 100% a year, compounded every minute.
    rates.emplace_back(rateOver(100'000, 60));
    // Typical monthly and daily rates.
    rates.emplace_back(rateOver(5'000, 30 * 24 * 3600));
    rates.emplace_back(rateOver(12'000, 24 * 3600));
    // 19 digit rate.
    rates.emplace_back(1234567890123456789LL, -22);

    std::size_t cases = 0;
    std::size_t mismatches = 0;
    for (auto const& r : rates)
    {
        for (std::uint32_t const n : sampleCounts(kMaxCount))
        {
            if (r * n > Number{137})
                continue;
            ++cases;
            Number const expected = referencePowerMinusOne(r, n);
            Number const actual = computePowerMinusOneExact(r, n);
            if (actual != expected && ++mismatches <= 10)
            {
                ADD_FAILURE() << "r=" << r << " n=" << n << " actual=" << actual
                              << " expected=" << expected;
            }
        }
    }
    EXPECT_GT(cases, 1'000);
    EXPECT_EQ(mismatches, 0);
}

TEST(LoanPaymentFactor, edge_cases)
{
    EXPECT_EQ(computePowerMinusOneExact(0, 0), 0);
    EXPECT_EQ(computePowerMinusOneExact(0, 100), 0);
    EXPECT_EQ(computePowerMinusOneExact(Number{5, -2}, 0), 0);
    // n = 1 returns r.
    for (Number const& r :
         {Number{1, -15}, Number{5, -2}, Number{1}, Number{1234567890123456789LL, -22}})
        EXPECT_EQ(computePowerMinusOneExact(r, 1), r);
    // (1 + 1)^n - 1 = 2^n - 1, exact.
    EXPECT_EQ(computePowerMinusOneExact(Number{1}, 2), 3);
    EXPECT_EQ(computePowerMinusOneExact(Number{1}, 10), 1023);
    EXPECT_EQ(computePowerMinusOneExact(Number{1}, 62), Number{4611686018427387903LL});
    // 2^63 - 1 is kMaxRep, the largest integer mantissa.
    EXPECT_EQ(
        computePowerMinusOneExact(Number{1}, 63),
        Number{static_cast<std::int64_t>(Number::kMaxRep)});
    // (1.05)^3 - 1 = 0.157625
    EXPECT_EQ(computePowerMinusOneExact(Number{5, -2}, 3), (Number{157625, -6}));
}

// The rounding mode of the caller changes neither the path taken nor the
// conversion, on any mantissa scale.
TEST(LoanPaymentFactor, ignores_the_caller_rounding_mode)
{
    for (auto const scale : {
             MantissaRange::MantissaScale::Small,
             MantissaRange::MantissaScale::LargeLegacy,
             MantissaRange::MantissaScale::Large320,
             MantissaRange::MantissaScale::Large330,
         })
    {
        NumberMantissaScaleGuard const scaleGuard{scale};
        for (auto const& [r, n] : std::vector<std::pair<Number, std::uint32_t>>{
                 {rateOver(100'000, 60), 1'000'000},
                 {rateOver(60, 60), 30},
                 {Number{7, -9}, kMaxCount},
                 {Number{1234567890123456789LL, -45}, 3},
                 {Number{1}, 10'000},
             })
        {
            Number const nearest = computePowerMinusOneExact(r, n);
            for (auto const mode : {
                     Number::RoundingMode::Upward,
                     Number::RoundingMode::Downward,
                     Number::RoundingMode::TowardsZero,
                 })
            {
                NumberRoundModeGuard const guard{mode};
                EXPECT_EQ(computePowerMinusOneExact(r, n), nearest) << "r=" << r << " n=" << n;
            }
        }
    }
}

// Above kMaxRep a Number mantissa is a multiple of 10, so the neighbors of a
// value just above kMaxRep are kMaxRep and kMaxRepUp, with the midpoint at
// kMaxRep + 1.5. For a tiny rate the result is n * r, so a rate whose n * m
// lands there checks the conversion.
TEST(LoanPaymentFactor, rounds_at_the_largest_mantissa)
{
    auto const maxRep = static_cast<std::int64_t>(Number::kMaxRep);
    auto const maxRepUp = static_cast<std::int64_t>(Number::kMaxRepUp / 10);
    struct Case
    {
        std::int64_t rateMantissa;
        std::uint32_t count;
        Number expected;
    };
    for (auto const& [m, n, expected] : std::vector<Case>{
             // kMaxRep + 0.5: below the midpoint, although it is a tie at 19 digits.
             {.rateMantissa = 6148914691236517205LL, .count = 15, .expected = Number{maxRep, -59}},
             // kMaxRep + 1
             {.rateMantissa = 4611686018427387904LL, .count = 2, .expected = Number{maxRep, -60}},
             // kMaxRep + 1.4
             {.rateMantissa = 7686143364045646507LL, .count = 12, .expected = Number{maxRep, -59}},
             // kMaxRep + 1.6
             {
                 .rateMantissa = 3506985565344021220LL,
                 .count = 263,
                 .expected = Number{maxRepUp, -57},
             },
             // kMaxRep + 2
             {.rateMantissa = 3074457345618258603LL, .count = 3, .expected = Number{maxRepUp, -59}},
             // kMaxRep + 3 = kMaxRepUp
             {.rateMantissa = 4611686018427387905LL, .count = 2, .expected = Number{maxRepUp, -59}},
             // 9223372036854775825: a tie at 18 digits, broken upward.
             {
                 .rateMantissa = 1844674407370955165LL,
                 .count = 5,
                 .expected = Number{922337203685477583LL, -59},
             },
         })
    {
        Number const r{m, -60};
        EXPECT_EQ(computePowerMinusOneExact(r, n), expected) << "r=" << r << " n=" << n;
    }
}

// Below r * n = 2^-81 the result is n * r, rounded to nearest with the higher
// terms breaking a tie upward, without fixed point.
TEST(LoanPaymentFactor, tiny_rates)
{
    // Rates on both sides of the cutover, against the reference.
    std::size_t cases = 0;
    for (int exp = -45; exp <= -20; ++exp)
    {
        // Rates from 1 to 9.2 times 10^exp.
        for (Number const& r : {
                 Number{1, exp},
                 Number{3, exp},
                 Number{7, exp},
                 Number{1234567890123456789LL, exp - 18},
                 Number{2000000000000000001LL, exp - 18},
             })
        {
            for (std::uint32_t const n : {2U, 3U, 5U, 1'000U, kMaxCount})
            {
                ++cases;
                EXPECT_EQ(computePowerMinusOneExact(r, n), referencePowerMinusOne(r, n))
                    << "r=" << r << " n=" << n;
            }
        }
    }
    EXPECT_GT(cases, 600);

    // 5 * 2.000000000000000001 = 10.000000000000000005 is a tie at 19 digits;
    // the r^2 terms put the true value above it.
    EXPECT_EQ(
        computePowerMinusOneExact(Number{2000000000000000001LL, -48}, 5),
        (Number{1000000000000000001LL, -47}));

    // Rates near the smallest Number, where fixed point would need about
    // 100,000 bits. n * m fits 19 digits, so the result is exact.
    for (int const exp : {Number::kMinExponent, Number::kMinExponent + 10, -10'000})
    {
        std::int64_t const m = 1234567890123456789LL;
        Number const r{m, exp};
        EXPECT_EQ(computePowerMinusOneExact(r, 2), (Number{2 * m, exp}));
        EXPECT_EQ(computePowerMinusOneExact(r, 7), (Number{7 * m, exp}));
    }
    // The largest count: n * m = 88373811550314701154147732, rounded once to
    // 19 digits.
    Number const r{1234567890123456789LL, -30'000};
    EXPECT_EQ(computePowerMinusOneExact(r, kMaxCount), (Number{8837381155031470115LL, -29'993}));
}

// A rate can be above 1: 100% a year over 2^32 seconds gives r = 136.19.
TEST(LoanPaymentFactor, rate_above_one)
{
    Number const longest = rateOver(100'000, 4'294'967'295U);
    EXPECT_GT(longest, Number{136});
    EXPECT_LT(longest, Number{137});
    std::vector<std::pair<Number, std::uint32_t>> const cases{
        {longest, 1},
        {longest / 2, 2},
        {longest / 3, 3},
        {longest / 7, 7},
        {Number{68}, 2},
        {Number{137}, 1},
        {Number{2}, 60},
        {Number{1, -1}, 1'369},
        {Number{1234567890123456789LL, -17}, 11},
    };
    for (auto const& [r, n] : cases)
    {
        EXPECT_EQ(computePowerMinusOneExact(r, n), referencePowerMinusOne(r, n))
            << "r=" << r << " n=" << n;
    }
}

// The function has no bound on r * n other than the result fitting a Number,
// which holds up to r * n = 75,000.
TEST(LoanPaymentFactor, large_rate_times_count)
{
    std::vector<std::pair<Number, std::uint32_t>> const cases{
        {Number{1, -5}, 100'000'000},                     // r * n = 1,000
        {Number{1, -5}, 1'000'000'000},                   // 10,000
        {Number{1, -5}, 4'000'000'000U},                  // 40,000
        {Number{17, -6}, 4'294'967'295U},                 // 73,014
        {Number{1}, 1'000},                               // 2^1000 - 1
        {Number{1}, 74'000},                              // 2^74000 - 1
        {Number{1, 3}, 75},                               // 75,000, the limit
        {Number{5000}, 15},                               // 75,000, a large rate
        {Number{1234567890123456789LL, -22}, 1'000'000},  // 19 digit rate, 123
    };
    for (auto const& [r, n] : cases)
    {
        EXPECT_EQ(computePowerMinusOneExact(r, n), referencePowerMinusOne(r, n))
            << "r=" << r << " n=" << n;
    }

    // Out of range products throw before any big integer is built, even for an
    // absurd rate. 1e-5 * (2^32 - 1) is about 42,949 and is in range.
    for (auto const& [r, n] : std::vector<std::pair<Number, std::uint32_t>>{
             {Number{1}, 100'000},
             {Number{1, 3}, 76},
             {Number{1, 1000}, 1},
         })
    {
        EXPECT_THROW((void)computePowerMinusOneExact(r, n), std::overflow_error)
            << "r=" << r << " n=" << n;
    }
    EXPECT_NO_THROW((void)computePowerMinusOneExact(Number{1, -5}, 4'294'967'295U));
}

// The result is the exact value rounded to the digits of the active mantissa
// scale: the 19 digit scales agree with the reference and with each other, and
// the 16 digit scale is within one unit of its last digit of the 19 digit
// value.
TEST(LoanPaymentFactor, mantissa_scales)
{
    namespace mp = boost::multiprecision;

    // Numbers are built under the scale they are used in, and a rate is
    // rounded to the digits of the scale, so each result keeps its rate.
    struct Result
    {
        std::int64_t rateMantissa;
        int rateExponent;
        std::uint32_t count;
        std::int64_t mantissa;
        int exponent;

        bool
        operator==(Result const&) const = default;
    };
    auto const run = [&](MantissaRange::MantissaScale scale, bool compareToReference) {
        NumberMantissaScaleGuard const guard{scale};
        std::vector<Number> const rates{
            Number{1, -15},
            Number{7, -9},
            rateOver(60, 60),
            rateOver(100'000, 60),
            rateOver(12'000, 24 * 3600),
            Number{1234567890123456789LL, -22},
            Number{1},
        };
        std::vector<Result> results;
        std::size_t cases = 0;
        for (auto const& r : rates)
        {
            for (std::uint32_t const n : sampleCounts(kMaxCount))
            {
                if (r * n > Number{137} || (cases++ % 5) != 0)
                    continue;
                Number const actual = computePowerMinusOneExact(r, n);
                results.push_back({
                    .rateMantissa = r.mantissa(),
                    .rateExponent = r.exponent(),
                    .count = n,
                    .mantissa = actual.mantissa(),
                    .exponent = actual.exponent(),
                });
                if (compareToReference)
                {
                    EXPECT_EQ(actual, referencePowerMinusOne(r, n)) << "r=" << r << " n=" << n;
                }
            }
        }
        return results;
    };

    auto const legacy = run(MantissaRange::MantissaScale::LargeLegacy, true);
    EXPECT_GT(legacy.size(), 100);
    EXPECT_TRUE(run(MantissaRange::MantissaScale::Large320, true) == legacy);
    EXPECT_TRUE(run(MantissaRange::MantissaScale::Large330, true) == legacy);

    // The 16 digit result for a rate, against the 19 digit result for the same
    // rate.
    for (auto const& small : run(MantissaRange::MantissaScale::Small, false))
    {
        Number const wide =
            computePowerMinusOneExact(Number{small.rateMantissa, small.rateExponent}, small.count);
        // Both values at the finer exponent, as integers.
        int const exp = std::min(small.exponent, wide.exponent());
        Int const narrow = Int{small.mantissa} * mp::pow(Int{10}, small.exponent - exp);
        Int const exact = Int{wide.mantissa()} * mp::pow(Int{10}, wide.exponent() - exp);
        Int const diff = narrow > exact ? narrow - exact : exact - narrow;
        // diff <= 2e-15 * exact
        EXPECT_LE(diff * Int{500'000'000'000'000LL}, exact)
            << "rate " << small.rateMantissa << "e" << small.rateExponent << " n " << small.count
            << " small " << small.mantissa << "e" << small.exponent << " wide " << wide;
    }
}

}  // namespace xrpl
