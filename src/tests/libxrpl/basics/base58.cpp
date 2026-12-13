#include <xrpl/protocol/detail/token_errors.h>

#include <boost/multiprecision/cpp_int.hpp>  // IWYU pragma: keep

#include <gtest/gtest.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#ifndef _MSC_VER

#include <xrpl/protocol/detail/b58_utils.h>
#include <xrpl/protocol/tokens.h>

#include <array>
#include <cstddef>
#include <random>
#include <span>
#include <sstream>
#include <utility>

namespace xrpl::test {
namespace {

[[nodiscard]] inline auto
randEngine() -> std::mt19937&
{
    static std::mt19937 kR = [] {
        std::random_device rd;
        return std::mt19937{rd()};
    }();
    return kR;
}

constexpr int kNumTokenTypeIndexes = 9;

[[nodiscard]] inline auto
tokenTypeAndSize(int i) -> std::tuple<xrpl::TokenType, std::size_t>
{
    assert(i < kNumTokenTypeIndexes);

    switch (i)
    {
        using enum xrpl::TokenType;
        case 0:
            return {None, 20};
        case 1:
            return {NodePublic, 32};
        case 2:
            return {NodePublic, 33};
        case 3:
            return {NodePrivate, 32};
        case 4:
            return {AccountID, 20};
        case 5:
            return {AccountPublic, 32};
        case 6:
            return {AccountPublic, 33};
        case 7:
            return {AccountSecret, 32};
        case 8:
            return {FamilySeed, 16};
        default:
            throw std::invalid_argument(
                "Invalid token selection passed to tokenTypeAndSize() "
                "in " __FILE__);
    }
}

[[nodiscard]] inline auto
randomTokenTypeAndSize() -> std::tuple<xrpl::TokenType, std::size_t>
{
    using namespace xrpl;
    auto& rng = randEngine();
    std::uniform_int_distribution<> d(0, 8);
    return tokenTypeAndSize(d(rng));
}

// Return the token type and subspan of `d` to use as test data.
[[nodiscard]] inline auto
randomB256TestData(std::span<std::uint8_t> d)
    -> std::tuple<xrpl::TokenType, std::span<std::uint8_t>>
{
    auto& rng = randEngine();
    std::uniform_int_distribution<std::uint8_t> dist(0, 255);
    auto [tokType, tokSize] = randomTokenTypeAndSize();
    std::generate(d.begin(), d.begin() + tokSize, [&] { return dist(rng); });
    return {tokType, d.subspan(0, tokSize)};
}

inline void
printAsChar(std::span<std::uint8_t> a, std::span<std::uint8_t> b)
{
    auto const asString = [](std::span<std::uint8_t> s) {
        std::string r;
        r.resize(s.size());
        std::ranges::copy(s, r.begin());
        return r;
    };
    auto const sa = asString(a);
    auto const sb = asString(b);
    std::cerr << "\n\n" << sa << "\n" << sb << "\n";
}

inline void
printAsInt(std::span<std::uint8_t> a, std::span<std::uint8_t> b)
{
    auto const asString = [](std::span<std::uint8_t> s) -> std::string {
        std::stringstream sstr;
        for (auto const i : s)
        {
            sstr << std::setw(3) << int(i) << ',';
        }
        return sstr.str();
    };
    auto const sa = asString(a);
    auto const sb = asString(b);
    std::cerr << "\n\n" << sa << "\n" << sb << "\n";
}

}  // namespace

namespace multiprecision_utils {

[[nodiscard]] boost::multiprecision::checked_uint512_t
toBoostMP(std::span<std::uint64_t> in)
{
    boost::multiprecision::checked_uint512_t mbp = 0;
    for (auto const& i : std::views::reverse(in))
    {
        mbp <<= 64;
        mbp += i;
    }
    return mbp;
}

[[nodiscard]] std::vector<std::uint64_t>
randomBigInt(std::uint8_t minSize = 1, std::uint8_t maxSize = 5)
{
    auto& eng = randEngine();
    std::uniform_int_distribution<std::uint8_t> numCoeffDist(minSize, maxSize);
    std::uniform_int_distribution<std::uint64_t> dist;
    auto const numCoeff = numCoeffDist(eng);
    std::vector<std::uint64_t> coeffs;
    coeffs.reserve(numCoeff);
    for (auto i = 0uz; i < numCoeff; ++i)
    {
        coeffs.push_back(dist(eng));
    }
    return coeffs;
}
}  // namespace multiprecision_utils

struct Base58MultiprecisionTest : public ::testing::Test
{
    static constexpr std::size_t kIters = 100000;

    std::mt19937& eng = randEngine();
    std::uniform_int_distribution<std::uint64_t> dist;
    std::uniform_int_distribution<std::uint64_t> dist1{1};
};

TEST_F(Base58MultiprecisionTest, div_rem_matches_boost)
{
    using namespace boost::multiprecision;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::uint64_t const d = dist(eng);
        if (d == 0u)
            continue;
        auto bigInt = multiprecision_utils::randomBigInt();
        auto const boostBigInt =
            multiprecision_utils::toBoostMP(std::span<std::uint64_t>(bigInt.data(), bigInt.size()));

        auto const refDiv = boostBigInt / d;
        auto const refMod = boostBigInt % d;

        auto const mod = b58_fast::detail::inplaceBigintDivRem(
            std::span<uint64_t>(bigInt.data(), bigInt.size()), d);
        auto const foundDiv = multiprecision_utils::toBoostMP(bigInt);
        EXPECT_EQ(refMod.convert_to<std::uint64_t>(), mod);
        EXPECT_EQ(foundDiv, refDiv);
    }
}

TEST_F(Base58MultiprecisionTest, add_matches_boost)
{
    using namespace boost::multiprecision;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::uint64_t const d = dist(eng);
        auto bigInt = multiprecision_utils::randomBigInt(/*minSize*/ 2);
        if (bigInt[bigInt.size() - 1] == std::numeric_limits<std::uint64_t>::max())
        {
            bigInt[bigInt.size() - 1] -= 1;  // Prevent overflow
        }
        auto const boostBigInt =
            multiprecision_utils::toBoostMP(std::span<std::uint64_t>(bigInt.data(), bigInt.size()));

        auto const refAdd = boostBigInt + d;

        auto const result = b58_fast::detail::inplaceBigintAdd(
            std::span<uint64_t>(bigInt.data(), bigInt.size()), d);
        EXPECT_EQ(result, TokenCodecErrc::Success);
        auto const foundAdd = multiprecision_utils::toBoostMP(bigInt);
        EXPECT_EQ(refAdd, foundAdd);
    }
}

TEST_F(Base58MultiprecisionTest, add_reports_overflow)
{
    using namespace boost::multiprecision;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::uint64_t const d = dist1(eng);
        // Force overflow
        std::vector<std::uint64_t> bigInt(5, std::numeric_limits<std::uint64_t>::max());

        auto const boostBigInt =
            multiprecision_utils::toBoostMP(std::span<std::uint64_t>(bigInt.data(), bigInt.size()));

        auto const refAdd = boostBigInt + d;

        auto const result = b58_fast::detail::inplaceBigintAdd(
            std::span<uint64_t>(bigInt.data(), bigInt.size()), d);
        EXPECT_EQ(result, TokenCodecErrc::OverflowAdd);
        auto const foundAdd = multiprecision_utils::toBoostMP(bigInt);
        EXPECT_NE(refAdd, foundAdd);
    }
}

TEST_F(Base58MultiprecisionTest, mul_matches_boost)
{
    using namespace boost::multiprecision;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::uint64_t const d = dist(eng);
        auto bigInt = multiprecision_utils::randomBigInt(/* minSize */ 2);
        // inplace mul requires the most significant coeff to be zero to
        // hold the result.
        bigInt[bigInt.size() - 1] = 0;
        auto const boostBigInt =
            multiprecision_utils::toBoostMP(std::span<std::uint64_t>(bigInt.data(), bigInt.size()));

        auto const refMul = boostBigInt * d;

        auto const result = b58_fast::detail::inplaceBigintMul(
            std::span<uint64_t>(bigInt.data(), bigInt.size()), d);
        EXPECT_EQ(result, TokenCodecErrc::Success);
        auto const foundMul = multiprecision_utils::toBoostMP(bigInt);
        EXPECT_EQ(refMul, foundMul);
    }
}

TEST_F(Base58MultiprecisionTest, mul_reports_input_too_large)
{
    using namespace boost::multiprecision;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::uint64_t const d = dist1(eng);
        // Force overflow
        std::vector<std::uint64_t> bigInt(5, std::numeric_limits<std::uint64_t>::max());
        auto const boostBigInt =
            multiprecision_utils::toBoostMP(std::span<std::uint64_t>(bigInt.data(), bigInt.size()));

        auto const refMul = boostBigInt * d;

        auto const result = b58_fast::detail::inplaceBigintMul(
            std::span<uint64_t>(bigInt.data(), bigInt.size()), d);
        EXPECT_EQ(result, TokenCodecErrc::InputTooLarge);
        auto const foundMul = multiprecision_utils::toBoostMP(bigInt);
        EXPECT_NE(refMul, foundMul);
    }
}

// b58_fast must agree with the reference implementation for both raw and
// token-framed data, in each direction.
struct Base58FastMatchesRefTest : public ::testing::Test
{
    static void
    testRawEncode(std::span<std::uint8_t> b256Data)
    {
        std::array<std::uint8_t, 64> b58ResultBuf[2];
        std::array<std::span<std::uint8_t>, 2> b58Result;

        std::array<std::uint8_t, 64> b256ResultBuf[2];
        std::array<std::span<std::uint8_t>, 2> b256Result;
        for (auto i = 0uz; i < 2; ++i)
        {
            std::span const outBuf{b58ResultBuf[i]};
            if (i == 0)
            {
                auto const r = xrpl::b58_fast::detail::b256ToB58Be(b256Data, outBuf);
                EXPECT_TRUE(r);
                b58Result[i] = r.value();
            }
            else
            {
                std::array<std::uint8_t, 128> tmpBuf{};
                std::string const s = xrpl::b58_ref::detail::encodeBase58(
                    b256Data.data(), b256Data.size(), tmpBuf.data(), tmpBuf.size());
                EXPECT_TRUE(s.size());
                b58Result[i] = outBuf.subspan(0, s.size());
                std::ranges::copy(s, b58Result[i].begin());
            }
        }
        auto const rawB58SameSize = b58Result[0].size() == b58Result[1].size();
        EXPECT_TRUE(rawB58SameSize);
        if (rawB58SameSize)
        {
            auto const rawB58SameData =
                memcmp(b58Result[0].data(), b58Result[1].data(), b58Result[0].size()) == 0;
            EXPECT_TRUE(rawB58SameData);
            if (!rawB58SameData)
            {
                printAsChar(b58Result[0], b58Result[1]);
            }
        }

        for (auto i = 0uz; i < 2; ++i)
        {
            std::span const outBuf{b256ResultBuf[i].data(), b256ResultBuf[i].size()};
            if (i == 0)
            {
                std::string const in(
                    b58Result[i].data(), b58Result[i].data() + b58Result[i].size());
                auto const r = xrpl::b58_fast::detail::b58ToB256Be(in, outBuf);
                EXPECT_TRUE(r);
                b256Result[i] = r.value();
            }
            else
            {
                std::string const st(b58Result[i].begin(), b58Result[i].end());
                std::string const s = xrpl::b58_ref::detail::decodeBase58(st);
                EXPECT_TRUE(s.size());
                b256Result[i] = outBuf.subspan(0, s.size());
                std::ranges::copy(s, b256Result[i].begin());
            }
        }

        auto const rawB256SameSize = b256Result[0].size() == b256Result[1].size();
        EXPECT_TRUE(rawB256SameSize);
        if (rawB256SameSize)
        {
            auto const rawB256SameData =
                memcmp(b256Result[0].data(), b256Result[1].data(), b256Result[0].size()) == 0;
            EXPECT_TRUE(rawB256SameData);
            if (!rawB256SameData)
            {
                printAsInt(b256Result[0], b256Result[1]);
            }
        }
    }

    static void
    testTokenEncode(xrpl::TokenType const tokType, std::span<std::uint8_t> b256Data)
    {
        std::array<std::uint8_t, 64> b58ResultBuf[2];
        std::array<std::span<std::uint8_t>, 2> b58Result;

        std::array<std::uint8_t, 64> b256ResultBuf[2];
        std::array<std::span<std::uint8_t>, 2> b256Result;
        for (auto i = 0uz; i < 2; ++i)
        {
            std::span const outBuf{b58ResultBuf[i].data(), b58ResultBuf[i].size()};
            if (i == 0)
            {
                auto const r = xrpl::b58_fast::encodeBase58Token(tokType, b256Data, outBuf);
                EXPECT_TRUE(r);
                b58Result[i] = r.value();
            }
            else
            {
                std::string const s =
                    xrpl::b58_ref::encodeBase58Token(tokType, b256Data.data(), b256Data.size());
                EXPECT_TRUE(s.size());
                b58Result[i] = outBuf.subspan(0, s.size());
                std::ranges::copy(s, b58Result[i].begin());
            }
        }
        auto const tokenB58SameSize = b58Result[0].size() == b58Result[1].size();
        EXPECT_TRUE(tokenB58SameSize);
        if (tokenB58SameSize)
        {
            auto const tokenB58SameData =
                memcmp(b58Result[0].data(), b58Result[1].data(), b58Result[0].size()) == 0;
            EXPECT_TRUE(tokenB58SameData);
            if (!tokenB58SameData)
            {
                printAsChar(b58Result[0], b58Result[1]);
            }
        }

        for (auto i = 0uz; i < 2; ++i)
        {
            std::span const outBuf{b256ResultBuf[i].data(), b256ResultBuf[i].size()};
            if (i == 0)
            {
                std::string const in(
                    b58Result[i].data(), b58Result[i].data() + b58Result[i].size());
                auto const r = xrpl::b58_fast::decodeBase58Token(tokType, in, outBuf);
                EXPECT_TRUE(r);
                b256Result[i] = r.value();
            }
            else
            {
                std::string const st(b58Result[i].begin(), b58Result[i].end());
                std::string const s = xrpl::b58_ref::decodeBase58Token(st, tokType);
                EXPECT_TRUE(s.size());
                b256Result[i] = outBuf.subspan(0, s.size());
                std::ranges::copy(s, b256Result[i].begin());
            }
        }

        auto const tokenB256SameSize = b256Result[0].size() == b256Result[1].size();
        EXPECT_TRUE(tokenB256SameSize);
        if (tokenB256SameSize)
        {
            auto const tokenB256SameData =
                memcmp(b256Result[0].data(), b256Result[1].data(), b256Result[0].size()) == 0;
            EXPECT_TRUE(tokenB256SameData);
            if (!tokenB256SameData)
            {
                printAsInt(b256Result[0], b256Result[1]);
            }
        }
    }

    static void
    testIt(xrpl::TokenType const tokType, std::span<std::uint8_t> b256Data)
    {
        testRawEncode(b256Data);
        testTokenEncode(tokType, b256Data);
    }
};

TEST_F(Base58FastMatchesRefTest, every_token_type_over_every_byte_value)
{
    // Data where every byte is the same, for byte values 0-255.
    for (int i = 0; i < kNumTokenTypeIndexes; ++i)
    {
        std::array<std::uint8_t, 128> b256DataBuf{};
        auto const [tokType, tokSize] = tokenTypeAndSize(i);
        for (int d = 0; d <= 255; ++d)
        {
            memset(b256DataBuf.data(), d, tokSize);
            testIt(tokType, std::span(b256DataBuf.data(), tokSize));
        }
    }
}

TEST_F(Base58FastMatchesRefTest, random_data)
{
    constexpr std::size_t kIters = 100000;

    for (auto i = 0uz; i < kIters; ++i)
    {
        std::array<std::uint8_t, 128> b256DataBuf{};
        auto const [tokType, b256Data] = randomB256TestData(b256DataBuf);
        testIt(tokType, b256Data);
    }
}

TEST(Base58Test, length_ceiling)
{
    // Regression: the reference base58 decoder must reject pathological
    // inputs to bound the O(n^2) decode loop. The ceiling has to be
    // large enough for the longest legitimate token (a dilithium
    // NodePrivate or AccountSecret: 2565 binary bytes, 3503 base58 chars)
    // but reject anything that could be used as a CPU/memory amplification vector.

    // 'p' is a nonzero base58 digit; 'r' is the zero digit, which the
    // decoder strips as a leading zero before the ceiling applies.

    // A 1-MB base58 input must be rejected (DoS guard).
    std::string const huge(1u << 20, 'p');
    EXPECT_TRUE(xrpl::b58_ref::detail::decodeBase58(huge).empty());

    // Length just above the ceiling is rejected.
    std::string const overCeiling(5000, 'p');
    EXPECT_TRUE(xrpl::b58_ref::detail::decodeBase58(overCeiling).empty());

    // A dilithium-sized token (~1806 chars) must still decode.
    // We don't care about the exact bytes — only that the decoder
    // produced non-empty output for an input in the legitimate range.
    std::string const dilithiumSized(1806, 'p');
    EXPECT_FALSE(xrpl::b58_ref::detail::decodeBase58(dilithiumSized).empty());

    // A short token (the legacy 33-byte NodePublic at ~44 chars) still works.
    std::string const legacySized(44, 'p');
    EXPECT_FALSE(xrpl::b58_ref::detail::decodeBase58(legacySized).empty());
}

TEST(Base58Test, reference_fallback)
{
    using namespace xrpl::b58_ref::detail;
    using xrpl::TokenCodecErrc;
    using xrpl::TokenType;

    EXPECT_EQ(maxTokenPayload(TokenType::NodePublic), 1312u);
    EXPECT_EQ(maxTokenPayload(TokenType::AccountPublic), 1952u);
    EXPECT_EQ(maxTokenPayload(TokenType::NodePrivate), 2560u);
    EXPECT_EQ(maxTokenPayload(TokenType::AccountSecret), 2560u);
    EXPECT_EQ(maxTokenPayload(TokenType::AccountID), 0u);
    EXPECT_EQ(maxTokenPayload(TokenType::FamilySeed), 0u);
    EXPECT_EQ(maxTokenChars(TokenType::NodePublic), 1799u);
    EXPECT_EQ(maxTokenChars(TokenType::AccountPublic), 2673u);
    EXPECT_EQ(maxTokenChars(TokenType::NodePrivate), 3503u);
    EXPECT_EQ(maxTokenChars(TokenType::AccountSecret), 3503u);
    EXPECT_EQ(maxTokenChars(TokenType::AccountID), 0u);

    auto const tooLarge = TokenCodecErrc::InputTooLarge;
    EXPECT_TRUE(decodeFallbackAllowed(TokenType::NodePublic, tooLarge, 1799));
    EXPECT_FALSE(decodeFallbackAllowed(TokenType::NodePublic, tooLarge, 1800));
    EXPECT_TRUE(decodeFallbackAllowed(TokenType::NodePrivate, tooLarge, 3503));
    EXPECT_FALSE(decodeFallbackAllowed(TokenType::NodePrivate, tooLarge, 3504));
    EXPECT_FALSE(decodeFallbackAllowed(TokenType::AccountID, tooLarge, 60));
    EXPECT_FALSE(decodeFallbackAllowed(TokenType::FamilySeed, tooLarge, 60));
    EXPECT_FALSE(
        decodeFallbackAllowed(TokenType::NodePublic, TokenCodecErrc::MismatchedChecksum, 1799));
    EXPECT_FALSE(
        decodeFallbackAllowed(TokenType::NodePublic, TokenCodecErrc::MismatchedTokenType, 1799));
    EXPECT_TRUE(encodeFallbackAllowed(TokenType::NodePublic, tooLarge, 1312));
    EXPECT_FALSE(encodeFallbackAllowed(TokenType::NodePublic, tooLarge, 1313));
    EXPECT_TRUE(encodeFallbackAllowed(TokenType::AccountSecret, tooLarge, 2560));
    EXPECT_FALSE(encodeFallbackAllowed(TokenType::AccountSecret, tooLarge, 2561));
    EXPECT_FALSE(encodeFallbackAllowed(TokenType::AccountID, tooLarge, 20));
    EXPECT_FALSE(encodeFallbackAllowed(TokenType::NodePublic, TokenCodecErrc::InputTooSmall, 0));

    // Dilithium-sized payloads round-trip through the public codec, and an ML-DSA-65 account
    // public key.
    for (auto const& [type, size] :
         {std::pair{TokenType::NodePublic, 1312uz},
          std::pair{TokenType::NodePrivate, 2560uz},
          std::pair{TokenType::AccountPublic, 1952uz}})
    {
        std::string const payload(size, '\xAB');
        auto const encoded = xrpl::encodeBase58Token(type, payload.data(), payload.size());
        EXPECT_EQ(encoded.size(), maxTokenChars(type));
        EXPECT_EQ(xrpl::decodeBase58Token(encoded, type), payload);
    }
}

}  // namespace xrpl::test

TEST(Base58Test, encode_refused)
{
    using xrpl::TokenType;

    // An empty payload, a payload past its type's largest token, and an oversized payload of a
    // type with no reference fallback all encode to nothing.
    std::string const payload(1313, '\xAB');
    EXPECT_TRUE(xrpl::encodeBase58Token(TokenType::NodePublic, payload.data(), 0).empty());
    EXPECT_TRUE(xrpl::encodeBase58Token(TokenType::NodePublic, payload.data(), 1313).empty());
    EXPECT_FALSE(xrpl::encodeBase58Token(TokenType::NodePublic, payload.data(), 1312).empty());
    EXPECT_TRUE(xrpl::encodeBase58Token(TokenType::AccountID, payload.data(), 200).empty());
}

TEST(Base58Test, reference_decode_bound)
{
    using xrpl::TokenType;

    // The reference decoder refuses what the fast codec refuses: a key token longer than its
    // type's longest text, and a token of another type longer than the fast codec's 52 characters.
    std::string const overKey(1313, '\xAB');
    auto const longKey =
        xrpl::b58_ref::encodeBase58Token(TokenType::NodePublic, overKey.data(), overKey.size());
    EXPECT_EQ(longKey.size(), 1800u);
    EXPECT_TRUE(xrpl::b58_ref::decodeBase58Token(longKey, TokenType::NodePublic).empty());

    std::string const overSeed(40, '\xAB');
    auto const longSeed =
        xrpl::b58_ref::encodeBase58Token(TokenType::FamilySeed, overSeed.data(), overSeed.size());
    EXPECT_EQ(longSeed.size(), 61u);
    EXPECT_TRUE(xrpl::b58_ref::decodeBase58Token(longSeed, TokenType::FamilySeed).empty());

    // The longest key token still decodes.
    std::string const key(1312, '\xAB');
    auto const longest =
        xrpl::b58_ref::encodeBase58Token(TokenType::NodePublic, key.data(), key.size());
    EXPECT_EQ(longest.size(), 1799u);
    EXPECT_EQ(xrpl::b58_ref::decodeBase58Token(longest, TokenType::NodePublic), key);
}

#endif  // _MSC_VER
