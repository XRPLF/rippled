#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/protocol/Protocol.h>

#include <gtest/gtest.h>
#include <protocol/MigrateProofVectors.h>
#include <rs_migrate_cxxbridge/lib.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xrpl {
namespace {

using Bytes = std::vector<std::uint8_t>;

Bytes
receipt()
{
    auto const bytes = base64Decode(test::kMigrateReceiptProof);
    return {bytes.begin(), bytes.end()};
}

Bytes
binding()
{
    return *strUnHex(std::string{test::kMigrateBindingProof});
}

bool
verify(Bytes const& receipt, Bytes const& binding)
{
    return rs::migrate::verify({receipt.data(), receipt.size()}, {binding.data(), binding.size()});
}

}  // namespace

TEST(MigrateProof, accepts_the_receipt_with_its_binding)
{
    ASSERT_EQ(receipt().size(), kMigrateReceiptLength);
    ASSERT_EQ(binding().size(), 32u);
    EXPECT_TRUE(verify(receipt(), binding()));
}

TEST(MigrateProof, refuses_one_flipped_byte)
{
    auto const good = receipt();
    ASSERT_EQ(good.size(), kMigrateReceiptLength);
    // The first byte, a byte of the seal, the middle, and the last byte.
    for (std::size_t const at :
         {std::size_t{0}, std::size_t{100}, good.size() / 2, good.size() - 1})
    {
        auto bad = good;
        bad[at] ^= 0x01;
        EXPECT_FALSE(verify(bad, binding())) << "byte " << at;
    }
}

TEST(MigrateProof, refuses_another_binding)
{
    for (std::size_t const at : {std::size_t{0}, std::size_t{31}})
    {
        auto other = binding();
        other[at] ^= 0x01;
        EXPECT_FALSE(verify(receipt(), other)) << "byte " << at;
    }
    // A binding that is not 32 bytes.
    auto shorter = binding();
    shorter.pop_back();
    EXPECT_FALSE(verify(receipt(), shorter));
    EXPECT_FALSE(verify(receipt(), {}));
}

TEST(MigrateProof, refuses_another_length)
{
    auto shorter = receipt();
    shorter.pop_back();
    EXPECT_FALSE(verify(shorter, binding()));

    auto longer = receipt();
    longer.push_back(0);
    EXPECT_FALSE(verify(longer, binding()));

    EXPECT_FALSE(verify({}, binding()));

    // A receipt of another kind has another length: a composite receipt of
    // the same program is 8,134,326 bytes.
    EXPECT_FALSE(verify(Bytes(8'134'326), binding()));
}

TEST(MigrateProof, refuses_bytes_that_are_not_a_receipt)
{
    EXPECT_FALSE(verify(Bytes(kMigrateReceiptLength, 0x00), binding()));
    EXPECT_FALSE(verify(Bytes(kMigrateReceiptLength, 0xFF), binding()));
}

}  // namespace xrpl
