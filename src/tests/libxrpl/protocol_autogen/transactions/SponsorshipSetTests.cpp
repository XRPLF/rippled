// Auto-generated unit tests for transaction SponsorshipSet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/SponsorshipSet.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsSponsorshipSetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSponsorshipSet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const counterpartySponsorValue = canonical_ACCOUNT();
    auto const sponseeValue = canonical_ACCOUNT();
    auto const feeAmountDeltaValue = canonical_AMOUNT();
    auto const maxFeeValue = canonical_AMOUNT();
    auto const remainingOwnerCountDeltaValue = canonical_INT32();

    SponsorshipSetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setCounterpartySponsor(counterpartySponsorValue);
    builder.setSponsee(sponseeValue);
    builder.setFeeAmountDelta(feeAmountDeltaValue);
    builder.setMaxFee(maxFeeValue);
    builder.setRemainingOwnerCountDelta(remainingOwnerCountDeltaValue);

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
        auto const& expected = counterpartySponsorValue;
        auto const actualOpt = tx.getCounterpartySponsor();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCounterpartySponsor should be present";
        expectEqualField(expected, *actualOpt, "sfCounterpartySponsor");
        EXPECT_TRUE(tx.hasCounterpartySponsor());
    }

    {
        auto const& expected = sponseeValue;
        auto const actualOpt = tx.getSponsee();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfSponsee should be present";
        expectEqualField(expected, *actualOpt, "sfSponsee");
        EXPECT_TRUE(tx.hasSponsee());
    }

    {
        auto const& expected = feeAmountDeltaValue;
        auto const actualOpt = tx.getFeeAmountDelta();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfFeeAmountDelta should be present";
        expectEqualField(expected, *actualOpt, "sfFeeAmountDelta");
        EXPECT_TRUE(tx.hasFeeAmountDelta());
    }

    {
        auto const& expected = maxFeeValue;
        auto const actualOpt = tx.getMaxFee();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfMaxFee should be present";
        expectEqualField(expected, *actualOpt, "sfMaxFee");
        EXPECT_TRUE(tx.hasMaxFee());
    }

    {
        auto const& expected = remainingOwnerCountDeltaValue;
        auto const actualOpt = tx.getRemainingOwnerCountDelta();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfRemainingOwnerCountDelta should be present";
        expectEqualField(expected, *actualOpt, "sfRemainingOwnerCountDelta");
        EXPECT_TRUE(tx.hasRemainingOwnerCountDelta());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsSponsorshipSetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSponsorshipSetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    SponsorshipSetBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasCounterpartySponsor());
    EXPECT_FALSE(tx.getCounterpartySponsor().has_value());
    EXPECT_FALSE(tx.hasSponsee());
    EXPECT_FALSE(tx.getSponsee().has_value());
    EXPECT_FALSE(tx.hasFeeAmountDelta());
    EXPECT_FALSE(tx.getFeeAmountDelta().has_value());
    EXPECT_FALSE(tx.hasMaxFee());
    EXPECT_FALSE(tx.getMaxFee().has_value());
    EXPECT_FALSE(tx.hasRemainingOwnerCountDelta());
    EXPECT_FALSE(tx.getRemainingOwnerCountDelta().has_value());
}

}
