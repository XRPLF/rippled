// Auto-generated unit tests for transaction SetFee


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/SetFee.h>

#include <string>

namespace xrpl::transactions {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed.
TEST(TransactionsSetFeeTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSetFee"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const ledgerSequenceValue = canonical_UINT32();
    auto const baseFeeValue = canonical_UINT64();
    auto const referenceFeeUnitsValue = canonical_UINT32();
    auto const reserveBaseValue = canonical_UINT32();
    auto const reserveIncrementValue = canonical_UINT32();
    auto const baseFeeDropsValue = canonical_AMOUNT();
    auto const reserveBaseDropsValue = canonical_AMOUNT();
    auto const reserveIncrementDropsValue = canonical_AMOUNT();
    auto const gasLimitValue = canonical_UINT32();
    auto const bytecodeSizeLimitValue = canonical_UINT32();
    auto const gasPriceValue = canonical_UINT32();

    SetFeeBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setLedgerSequence(ledgerSequenceValue);
    builder.setBaseFee(baseFeeValue);
    builder.setReferenceFeeUnits(referenceFeeUnitsValue);
    builder.setReserveBase(reserveBaseValue);
    builder.setReserveIncrement(reserveIncrementValue);
    builder.setBaseFeeDrops(baseFeeDropsValue);
    builder.setReserveBaseDrops(reserveBaseDropsValue);
    builder.setReserveIncrementDrops(reserveIncrementDropsValue);
    builder.setGasLimit(gasLimitValue);
    builder.setBytecodeSizeLimit(bytecodeSizeLimitValue);
    builder.setGasPrice(gasPriceValue);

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
        auto const& expected = ledgerSequenceValue;
        auto const actualOpt = tx.getLedgerSequence();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLedgerSequence should be present";
        expectEqualField(expected, *actualOpt, "sfLedgerSequence");
        EXPECT_TRUE(tx.hasLedgerSequence());
    }

    {
        auto const& expected = baseFeeValue;
        auto const actualOpt = tx.getBaseFee();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBaseFee should be present";
        expectEqualField(expected, *actualOpt, "sfBaseFee");
        EXPECT_TRUE(tx.hasBaseFee());
    }

    {
        auto const& expected = referenceFeeUnitsValue;
        auto const actualOpt = tx.getReferenceFeeUnits();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfReferenceFeeUnits should be present";
        expectEqualField(expected, *actualOpt, "sfReferenceFeeUnits");
        EXPECT_TRUE(tx.hasReferenceFeeUnits());
    }

    {
        auto const& expected = reserveBaseValue;
        auto const actualOpt = tx.getReserveBase();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfReserveBase should be present";
        expectEqualField(expected, *actualOpt, "sfReserveBase");
        EXPECT_TRUE(tx.hasReserveBase());
    }

    {
        auto const& expected = reserveIncrementValue;
        auto const actualOpt = tx.getReserveIncrement();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfReserveIncrement should be present";
        expectEqualField(expected, *actualOpt, "sfReserveIncrement");
        EXPECT_TRUE(tx.hasReserveIncrement());
    }

    {
        auto const& expected = baseFeeDropsValue;
        auto const actualOpt = tx.getBaseFeeDrops();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBaseFeeDrops should be present";
        expectEqualField(expected, *actualOpt, "sfBaseFeeDrops");
        EXPECT_TRUE(tx.hasBaseFeeDrops());
    }

    {
        auto const& expected = reserveBaseDropsValue;
        auto const actualOpt = tx.getReserveBaseDrops();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfReserveBaseDrops should be present";
        expectEqualField(expected, *actualOpt, "sfReserveBaseDrops");
        EXPECT_TRUE(tx.hasReserveBaseDrops());
    }

    {
        auto const& expected = reserveIncrementDropsValue;
        auto const actualOpt = tx.getReserveIncrementDrops();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfReserveIncrementDrops should be present";
        expectEqualField(expected, *actualOpt, "sfReserveIncrementDrops");
        EXPECT_TRUE(tx.hasReserveIncrementDrops());
    }

    {
        auto const& expected = gasLimitValue;
        auto const actualOpt = tx.getGasLimit();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfGasLimit should be present";
        expectEqualField(expected, *actualOpt, "sfGasLimit");
        EXPECT_TRUE(tx.hasGasLimit());
    }

    {
        auto const& expected = bytecodeSizeLimitValue;
        auto const actualOpt = tx.getBytecodeSizeLimit();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfBytecodeSizeLimit should be present";
        expectEqualField(expected, *actualOpt, "sfBytecodeSizeLimit");
        EXPECT_TRUE(tx.hasBytecodeSizeLimit());
    }

    {
        auto const& expected = gasPriceValue;
        auto const actualOpt = tx.getGasPrice();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfGasPrice should be present";
        expectEqualField(expected, *actualOpt, "sfGasPrice");
        EXPECT_TRUE(tx.hasGasPrice());
    }

}

// Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsSetFeeTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testSetFeeNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values

    SetFeeBuilder builder{
        accountValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasLedgerSequence());
    EXPECT_FALSE(tx.getLedgerSequence().has_value());
    EXPECT_FALSE(tx.hasBaseFee());
    EXPECT_FALSE(tx.getBaseFee().has_value());
    EXPECT_FALSE(tx.hasReferenceFeeUnits());
    EXPECT_FALSE(tx.getReferenceFeeUnits().has_value());
    EXPECT_FALSE(tx.hasReserveBase());
    EXPECT_FALSE(tx.getReserveBase().has_value());
    EXPECT_FALSE(tx.hasReserveIncrement());
    EXPECT_FALSE(tx.getReserveIncrement().has_value());
    EXPECT_FALSE(tx.hasBaseFeeDrops());
    EXPECT_FALSE(tx.getBaseFeeDrops().has_value());
    EXPECT_FALSE(tx.hasReserveBaseDrops());
    EXPECT_FALSE(tx.getReserveBaseDrops().has_value());
    EXPECT_FALSE(tx.hasReserveIncrementDrops());
    EXPECT_FALSE(tx.getReserveIncrementDrops().has_value());
    EXPECT_FALSE(tx.hasGasLimit());
    EXPECT_FALSE(tx.getGasLimit().has_value());
    EXPECT_FALSE(tx.hasBytecodeSizeLimit());
    EXPECT_FALSE(tx.getBytecodeSizeLimit().has_value());
    EXPECT_FALSE(tx.hasGasPrice());
    EXPECT_FALSE(tx.getGasPrice().has_value());
}

}
