// Auto-generated unit tests for transaction AMMBid


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/AMMBid.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsAMMBidTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testAMMBid"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const assetValue = canonical_ISSUE();
    auto const asset2Value = canonical_ISSUE();
    auto const bidMinValue = canonical_AMOUNT();
    auto const bidMaxValue = canonical_AMOUNT();
    auto const authAccountsValue = canonical_ARRAY();

    AMMBidBuilder builder{
        accountValue,
        assetValue,
        asset2Value,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setBidMin(bidMinValue);
    builder.setBidMax(bidMaxValue);
    builder.setAuthAccounts(authAccountsValue);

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
    {
        auto const& expected = assetValue;
        auto const actual = tx.getAsset();
        expectEqualField(expected, actual, "sfAsset");
    }

    {
        auto const& expected = asset2Value;
        auto const actual = tx.getAsset2();
        expectEqualField(expected, actual, "sfAsset2");
    }

    // Verify optional fields
    {
        auto const& expected = bidMinValue;
        auto const actualOpt = tx.getBidMin();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBidMin should be present";
        expectEqualField(expected, *actualOpt, "sfBidMin");
        EXPECT_TRUE(tx.hasBidMin());
    }

    {
        auto const& expected = bidMaxValue;
        auto const actualOpt = tx.getBidMax();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBidMax should be present";
        expectEqualField(expected, *actualOpt, "sfBidMax");
        EXPECT_TRUE(tx.hasBidMax());
    }

    {
        auto const& expected = authAccountsValue;
        auto const actualOpt = tx.getAuthAccounts();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfAuthAccounts should be present";
        expectEqualField(expected, *actualOpt, "sfAuthAccounts");
        EXPECT_TRUE(tx.hasAuthAccounts());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsAMMBidTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testAMMBidNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const assetValue = canonical_ISSUE();
    auto const asset2Value = canonical_ISSUE();

    AMMBidBuilder builder{
        accountValue,
        assetValue,
        asset2Value,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasBidMin());
    EXPECT_FALSE(tx.getBidMin().has_value());
    EXPECT_FALSE(tx.hasBidMax());
    EXPECT_FALSE(tx.getBidMax().has_value());
    EXPECT_FALSE(tx.hasAuthAccounts());
    EXPECT_FALSE(tx.getAuthAccounts().has_value());
}

}
