// Auto-generated unit tests for transaction SponsorshipTransfer


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/SponsorshipTransfer.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsSponsorshipTransferTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSponsorshipTransfer"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const objectIDValue = canonical_UINT256();
    auto const sponseeValue = canonical_ACCOUNT();

    SponsorshipTransferBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setObjectID(objectIDValue);
    builder.setSponsee(sponseeValue);

    auto tx = builder.build(publicKey, secretKey);

    std::string reason;
    EXPECT_TRUE(tx.validate(reason)) << reason;

    // Verify signing was applied
    EXPECT_FALSE(tx.getSigningPubKey().empty());
    EXPECT_TRUE(tx.hasTxnSignature());

    // Verify common fields
    EXPECT_EQ(tx.getAccount(), accountValue);
    EXPECT_EQ(tx.getSequence(), sequenceValue);
    EXPECT_EQ(tx.getFee(), feeValue);

    // Verify required fields
    // Verify optional fields
    {
        auto const& expected = objectIDValue;
        auto const actualOpt = tx.getObjectID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfObjectID should be present";
        expectEqualField(expected, *actualOpt, "sfObjectID");
        EXPECT_TRUE(tx.hasObjectID());
    }

    {
        auto const& expected = sponseeValue;
        auto const actualOpt = tx.getSponsee();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfSponsee should be present";
        expectEqualField(expected, *actualOpt, "sfSponsee");
        EXPECT_TRUE(tx.hasSponsee());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsSponsorshipTransferTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSponsorshipTransferNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    SponsorshipTransferBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasObjectID());
    EXPECT_FALSE(tx.getObjectID().has_value());
    EXPECT_FALSE(tx.hasSponsee());
    EXPECT_FALSE(tx.getSponsee().has_value());
}

}
