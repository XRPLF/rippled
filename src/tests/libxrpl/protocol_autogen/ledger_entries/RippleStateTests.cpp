// Auto-generated unit tests for ledger entry RippleState


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/RippleState.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(RippleStateTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const balanceValue = canonical_AMOUNT();
    auto const lowLimitValue = canonical_AMOUNT();
    auto const highLimitValue = canonical_AMOUNT();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const lowNodeValue = canonical_UINT64();
    auto const lowQualityInValue = canonical_UINT32();
    auto const lowQualityOutValue = canonical_UINT32();
    auto const highNodeValue = canonical_UINT64();
    auto const highQualityInValue = canonical_UINT32();
    auto const highQualityOutValue = canonical_UINT32();
    auto const highSponsorValue = canonical_ACCOUNT();
    auto const lowSponsorValue = canonical_ACCOUNT();

    RippleStateBuilder builder{
        balanceValue,
        lowLimitValue,
        highLimitValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setLowNode(lowNodeValue);
    builder.setLowQualityIn(lowQualityInValue);
    builder.setLowQualityOut(lowQualityOutValue);
    builder.setHighNode(highNodeValue);
    builder.setHighQualityIn(highQualityInValue);
    builder.setHighQualityOut(highQualityOutValue);
    builder.setHighSponsor(highSponsorValue);
    builder.setLowSponsor(lowSponsorValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = balanceValue;
        auto const actual = entry.getBalance();
        expectEqualField(expected, actual, "sfBalance");
    }

    {
        auto const& expected = lowLimitValue;
        auto const actual = entry.getLowLimit();
        expectEqualField(expected, actual, "sfLowLimit");
    }

    {
        auto const& expected = highLimitValue;
        auto const actual = entry.getHighLimit();
        expectEqualField(expected, actual, "sfHighLimit");
    }

    {
        auto const& expected = previousTxnIDValue;
        auto const actual = entry.getPreviousTxnID();
        expectEqualField(expected, actual, "sfPreviousTxnID");
    }

    {
        auto const& expected = previousTxnLgrSeqValue;
        auto const actual = entry.getPreviousTxnLgrSeq();
        expectEqualField(expected, actual, "sfPreviousTxnLgrSeq");
    }

    {
        auto const& expected = lowNodeValue;
        auto const actualOpt = entry.getLowNode();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLowNode");
        EXPECT_TRUE(entry.hasLowNode());
    }

    {
        auto const& expected = lowQualityInValue;
        auto const actualOpt = entry.getLowQualityIn();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLowQualityIn");
        EXPECT_TRUE(entry.hasLowQualityIn());
    }

    {
        auto const& expected = lowQualityOutValue;
        auto const actualOpt = entry.getLowQualityOut();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLowQualityOut");
        EXPECT_TRUE(entry.hasLowQualityOut());
    }

    {
        auto const& expected = highNodeValue;
        auto const actualOpt = entry.getHighNode();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfHighNode");
        EXPECT_TRUE(entry.hasHighNode());
    }

    {
        auto const& expected = highQualityInValue;
        auto const actualOpt = entry.getHighQualityIn();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfHighQualityIn");
        EXPECT_TRUE(entry.hasHighQualityIn());
    }

    {
        auto const& expected = highQualityOutValue;
        auto const actualOpt = entry.getHighQualityOut();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfHighQualityOut");
        EXPECT_TRUE(entry.hasHighQualityOut());
    }

    {
        auto const& expected = highSponsorValue;
        auto const actualOpt = entry.getHighSponsor();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfHighSponsor");
        EXPECT_TRUE(entry.hasHighSponsor());
    }

    {
        auto const& expected = lowSponsorValue;
        auto const actualOpt = entry.getLowSponsor();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLowSponsor");
        EXPECT_TRUE(entry.hasLowSponsor());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(RippleStateTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const balanceValue = canonical_AMOUNT();
    auto const lowLimitValue = canonical_AMOUNT();
    auto const highLimitValue = canonical_AMOUNT();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    RippleStateBuilder builder{
        balanceValue,
        lowLimitValue,
        highLimitValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasLowNode());
    EXPECT_FALSE(entry.getLowNode().has_value());
    EXPECT_FALSE(entry.hasLowQualityIn());
    EXPECT_FALSE(entry.getLowQualityIn().has_value());
    EXPECT_FALSE(entry.hasLowQualityOut());
    EXPECT_FALSE(entry.getLowQualityOut().has_value());
    EXPECT_FALSE(entry.hasHighNode());
    EXPECT_FALSE(entry.getHighNode().has_value());
    EXPECT_FALSE(entry.hasHighQualityIn());
    EXPECT_FALSE(entry.getHighQualityIn().has_value());
    EXPECT_FALSE(entry.hasHighQualityOut());
    EXPECT_FALSE(entry.getHighQualityOut().has_value());
    EXPECT_FALSE(entry.hasHighSponsor());
    EXPECT_FALSE(entry.getHighSponsor().has_value());
    EXPECT_FALSE(entry.hasLowSponsor());
    EXPECT_FALSE(entry.getLowSponsor().has_value());
}
}
