// Auto-generated unit tests for transaction TrustSet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/TrustSet.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsTrustSetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testTrustSet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const limitAmountValue = canonical_AMOUNT();
    auto const qualityInValue = canonical_UINT32();
    auto const qualityOutValue = canonical_UINT32();

    TrustSetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setLimitAmount(limitAmountValue);
    builder.setQualityIn(qualityInValue);
    builder.setQualityOut(qualityOutValue);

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
        auto const& expected = limitAmountValue;
        auto const actualOpt = tx.getLimitAmount();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLimitAmount should be present";
        expectEqualField(expected, *actualOpt, "sfLimitAmount");
        EXPECT_TRUE(tx.hasLimitAmount());
    }

    {
        auto const& expected = qualityInValue;
        auto const actualOpt = tx.getQualityIn();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfQualityIn should be present";
        expectEqualField(expected, *actualOpt, "sfQualityIn");
        EXPECT_TRUE(tx.hasQualityIn());
    }

    {
        auto const& expected = qualityOutValue;
        auto const actualOpt = tx.getQualityOut();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfQualityOut should be present";
        expectEqualField(expected, *actualOpt, "sfQualityOut");
        EXPECT_TRUE(tx.hasQualityOut());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsTrustSetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testTrustSetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    TrustSetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasLimitAmount());
    EXPECT_FALSE(tx.getLimitAmount().has_value());
    EXPECT_FALSE(tx.hasQualityIn());
    EXPECT_FALSE(tx.getQualityIn().has_value());
    EXPECT_FALSE(tx.hasQualityOut());
    EXPECT_FALSE(tx.getQualityOut().has_value());
}

}
