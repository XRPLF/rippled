// Auto-generated unit tests for ledger entry FeeSettings


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/FeeSettings.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(FeeSettingsTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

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
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    FeeSettingsBuilder builder{
    };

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
    builder.setPreviousTxnID(previousTxnIDValue);
    builder.setPreviousTxnLgrSeq(previousTxnLgrSeqValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = baseFeeValue;
        auto const actualOpt = entry.getBaseFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfBaseFee");
        EXPECT_TRUE(entry.hasBaseFee());
    }

    {
        auto const& expected = referenceFeeUnitsValue;
        auto const actualOpt = entry.getReferenceFeeUnits();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReferenceFeeUnits");
        EXPECT_TRUE(entry.hasReferenceFeeUnits());
    }

    {
        auto const& expected = reserveBaseValue;
        auto const actualOpt = entry.getReserveBase();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReserveBase");
        EXPECT_TRUE(entry.hasReserveBase());
    }

    {
        auto const& expected = reserveIncrementValue;
        auto const actualOpt = entry.getReserveIncrement();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReserveIncrement");
        EXPECT_TRUE(entry.hasReserveIncrement());
    }

    {
        auto const& expected = baseFeeDropsValue;
        auto const actualOpt = entry.getBaseFeeDrops();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfBaseFeeDrops");
        EXPECT_TRUE(entry.hasBaseFeeDrops());
    }

    {
        auto const& expected = reserveBaseDropsValue;
        auto const actualOpt = entry.getReserveBaseDrops();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReserveBaseDrops");
        EXPECT_TRUE(entry.hasReserveBaseDrops());
    }

    {
        auto const& expected = reserveIncrementDropsValue;
        auto const actualOpt = entry.getReserveIncrementDrops();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReserveIncrementDrops");
        EXPECT_TRUE(entry.hasReserveIncrementDrops());
    }

    {
        auto const& expected = gasLimitValue;
        auto const actualOpt = entry.getGasLimit();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfGasLimit");
        EXPECT_TRUE(entry.hasGasLimit());
    }

    {
        auto const& expected = bytecodeSizeLimitValue;
        auto const actualOpt = entry.getBytecodeSizeLimit();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfBytecodeSizeLimit");
        EXPECT_TRUE(entry.hasBytecodeSizeLimit());
    }

    {
        auto const& expected = gasPriceValue;
        auto const actualOpt = entry.getGasPrice();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfGasPrice");
        EXPECT_TRUE(entry.hasGasPrice());
    }

    {
        auto const& expected = previousTxnIDValue;
        auto const actualOpt = entry.getPreviousTxnID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnID");
        EXPECT_TRUE(entry.hasPreviousTxnID());
    }

    {
        auto const& expected = previousTxnLgrSeqValue;
        auto const actualOpt = entry.getPreviousTxnLgrSeq();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnLgrSeq");
        EXPECT_TRUE(entry.hasPreviousTxnLgrSeq());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(FeeSettingsTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};


    FeeSettingsBuilder builder{
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasBaseFee());
    EXPECT_FALSE(entry.getBaseFee().has_value());
    EXPECT_FALSE(entry.hasReferenceFeeUnits());
    EXPECT_FALSE(entry.getReferenceFeeUnits().has_value());
    EXPECT_FALSE(entry.hasReserveBase());
    EXPECT_FALSE(entry.getReserveBase().has_value());
    EXPECT_FALSE(entry.hasReserveIncrement());
    EXPECT_FALSE(entry.getReserveIncrement().has_value());
    EXPECT_FALSE(entry.hasBaseFeeDrops());
    EXPECT_FALSE(entry.getBaseFeeDrops().has_value());
    EXPECT_FALSE(entry.hasReserveBaseDrops());
    EXPECT_FALSE(entry.getReserveBaseDrops().has_value());
    EXPECT_FALSE(entry.hasReserveIncrementDrops());
    EXPECT_FALSE(entry.getReserveIncrementDrops().has_value());
    EXPECT_FALSE(entry.hasGasLimit());
    EXPECT_FALSE(entry.getGasLimit().has_value());
    EXPECT_FALSE(entry.hasBytecodeSizeLimit());
    EXPECT_FALSE(entry.getBytecodeSizeLimit().has_value());
    EXPECT_FALSE(entry.hasGasPrice());
    EXPECT_FALSE(entry.getGasPrice().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnID());
    EXPECT_FALSE(entry.getPreviousTxnID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnLgrSeq());
    EXPECT_FALSE(entry.getPreviousTxnLgrSeq().has_value());
}
}
