#include <xrpl/beast/utility/rngfill.h>

#include <xrpl/beast/xor_shift_engine.h>

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace beast {
namespace {

constexpr std::uint64_t kRngFillSeed{2024};

// Returns the bytes rngfill should produce: successive generator values, each
// copied in native byte order.
template <std::size_t N>
std::array<std::uint8_t, N>
expectedBytes(XorShiftEngine& g)
{
    using ResultType = XorShiftEngine::result_type;
    std::array<std::uint8_t, N> bytes{};
    for (std::size_t offset = 0; offset < N; offset += sizeof(ResultType))
    {
        ResultType const v = g();
        std::memcpy(bytes.data() + offset, &v, sizeof(ResultType));
    }
    return bytes;
}

}  // namespace

TEST(RngFill, array_holds_generator_values)
{
    XorShiftEngine g{kRngFillSeed};
    std::array<std::uint8_t, 32> bytes{};
    rngfill(bytes, g);

    XorShiftEngine reference{kRngFillSeed};
    EXPECT_EQ(bytes, expectedBytes<32>(reference));
    // Both generators drew the same number of values.
    EXPECT_EQ(g(), reference());
}

TEST(RngFill, array_matches_buffer_overload)
{
    XorShiftEngine arrayGen{kRngFillSeed};
    std::array<std::uint8_t, 64> fromArray{};
    rngfill(fromArray, arrayGen);

    XorShiftEngine bufferGen{kRngFillSeed};
    std::array<std::uint8_t, 64> fromBuffer{};
    rngfill(fromBuffer.data(), fromBuffer.size(), bufferGen);

    EXPECT_EQ(fromArray, fromBuffer);
}

TEST(RngFill, array_not_aligned_for_result_type)
{
    // A byte array has no alignment requirement, so it may start at an
    // address that is not suitably aligned for the generator's result_type.
    struct alignas(XorShiftEngine::result_type) Holder
    {
        std::uint8_t pad;
        std::array<std::uint8_t, 24> bytes;
    };
    static_assert(offsetof(Holder, bytes) % alignof(XorShiftEngine::result_type) != 0);

    Holder holder{};
    XorShiftEngine g{kRngFillSeed};
    rngfill(holder.bytes, g);

    XorShiftEngine reference{kRngFillSeed};
    EXPECT_EQ(holder.bytes, expectedBytes<24>(reference));
    EXPECT_EQ(holder.pad, 0);
}

TEST(RngFill, empty_array_draws_nothing)
{
    XorShiftEngine g{kRngFillSeed};
    std::array<std::uint8_t, 0> bytes{};
    rngfill(bytes, g);

    XorShiftEngine reference{kRngFillSeed};
    EXPECT_EQ(g(), reference());
}

}  // namespace beast
