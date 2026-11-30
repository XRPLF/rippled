// Auto-generated unit tests for transaction OracleSet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/OracleSet.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsOracleSetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testOracleSet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const oracleDocumentIDValue = canonical_UINT32();
    auto const providerValue = canonical_VL();
    auto const uRIValue = canonical_VL();
    auto const assetClassValue = canonical_VL();
    auto const lastUpdateTimeValue = canonical_UINT32();
    auto const priceDataSeriesValue = canonical_ARRAY();

    OracleSetBuilder builder{
        accountValue,
        oracleDocumentIDValue,
        lastUpdateTimeValue,
        priceDataSeriesValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setProvider(providerValue);
    builder.setURI(uRIValue);
    builder.setAssetClass(assetClassValue);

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
        auto const& expected = oracleDocumentIDValue;
        auto const actual = tx.getOracleDocumentID();
        expectEqualField(expected, actual, "sfOracleDocumentID");
    }

    {
        auto const& expected = lastUpdateTimeValue;
        auto const actual = tx.getLastUpdateTime();
        expectEqualField(expected, actual, "sfLastUpdateTime");
    }

    {
        auto const& expected = priceDataSeriesValue;
        auto const actual = tx.getPriceDataSeries();
        expectEqualField(expected, actual, "sfPriceDataSeries");
    }

    // Verify optional fields
    {
        auto const& expected = providerValue;
        auto const actualOpt = tx.getProvider();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfProvider should be present";
        expectEqualField(expected, *actualOpt, "sfProvider");
        EXPECT_TRUE(tx.hasProvider());
    }

    {
        auto const& expected = uRIValue;
        auto const actualOpt = tx.getURI();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfURI should be present";
        expectEqualField(expected, *actualOpt, "sfURI");
        EXPECT_TRUE(tx.hasURI());
    }

    {
        auto const& expected = assetClassValue;
        auto const actualOpt = tx.getAssetClass();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfAssetClass should be present";
        expectEqualField(expected, *actualOpt, "sfAssetClass");
        EXPECT_TRUE(tx.hasAssetClass());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsOracleSetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testOracleSetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const oracleDocumentIDValue = canonical_UINT32();
    auto const lastUpdateTimeValue = canonical_UINT32();
    auto const priceDataSeriesValue = canonical_ARRAY();

    OracleSetBuilder builder{
        accountValue,
        oracleDocumentIDValue,
        lastUpdateTimeValue,
        priceDataSeriesValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasProvider());
    EXPECT_FALSE(tx.getProvider().has_value());
    EXPECT_FALSE(tx.hasURI());
    EXPECT_FALSE(tx.getURI().has_value());
    EXPECT_FALSE(tx.hasAssetClass());
    EXPECT_FALSE(tx.getAssetClass().has_value());
}

}
