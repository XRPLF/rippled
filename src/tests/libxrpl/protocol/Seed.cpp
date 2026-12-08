#include <xrpl/protocol/Seed.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>

#include <gtest/gtest.h>

#include <string_view>

using namespace xrpl;

TEST(Seed, mnemonic_containing_you_restores_seed)
{
    // A seed whose RFC-1751 mnemonic contains the word "YOU".
    std::string_view const seedHex = "7E62AA0A1DF9FD789C6539382B0537E6";
    UInt128 seedValue;
    ASSERT_TRUE(seedValue.parseHex(seedHex));
    Seed const seed{Slice(seedValue.data(), seedValue.size())};

    // Encode the seed as a mnemonic, as wallet_propose does.
    auto const mnemonic = seedAs1751(seed);
    EXPECT_EQ(mnemonic, "SWAT MASK ALGA DAWN HEFT REID DUTY TRIO YOU FUR KERR TAD");

    // Passing the mnemonic back as a passphrase must restore the same seed.
    auto const restored = parseGenericSeed(mnemonic);
    ASSERT_TRUE(restored.has_value());
    EXPECT_EQ(strHex(*restored), seedHex);  // NOLINT(bugprone-unchecked-optional-access)
}
