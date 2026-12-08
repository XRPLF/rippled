#include <xrpl/crypto/csprng.h>

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

using namespace xrpl;

TEST(Csprng, get_values)
{
    auto& engine = cryptoPrng();

    // Two 64-bit draws that match would mean the engine is not producing output.
    EXPECT_NE(engine(), engine());

    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    engine(a.data(), a.size());
    engine(b.data(), b.size());
    EXPECT_NE(a, b);
}
