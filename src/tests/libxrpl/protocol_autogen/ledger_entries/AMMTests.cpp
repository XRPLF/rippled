// Auto-generated unit tests for ledger entry AMM


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/AMM.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(AMMTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const accountValue = canonical_ACCOUNT();
    auto const tradingFeeValue = canonical_UINT16();
    auto const voteSlotsValue = canonical_ARRAY();
    auto const auctionSlotValue = canonical_OBJECT();
    auto const lPTokenBalanceValue = canonical_AMOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const asset2Value = canonical_ISSUE();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    AMMBuilder builder{
        accountValue,
        lPTokenBalanceValue,
        assetValue,
        asset2Value,
        ownerNodeValue
    };

    builder.setTradingFee(tradingFeeValue);
    builder.setVoteSlots(voteSlotsValue);
    builder.setAuctionSlot(auctionSlotValue);
    builder.setPreviousTxnID(previousTxnIDValue);
    builder.setPreviousTxnLgrSeq(previousTxnLgrSeqValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = accountValue;
        auto const actual = entry.getAccount();
        expectEqualField(expected, actual, "sfAccount");
    }

    {
        auto const& expected = lPTokenBalanceValue;
        auto const actual = entry.getLPTokenBalance();
        expectEqualField(expected, actual, "sfLPTokenBalance");
    }

    {
        auto const& expected = assetValue;
        auto const actual = entry.getAsset();
        expectEqualField(expected, actual, "sfAsset");
    }

    {
        auto const& expected = asset2Value;
        auto const actual = entry.getAsset2();
        expectEqualField(expected, actual, "sfAsset2");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = tradingFeeValue;
        auto const actualOpt = entry.getTradingFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTradingFee");
        EXPECT_TRUE(entry.hasTradingFee());
    }

    {
        auto const& expected = voteSlotsValue;
        auto const actualOpt = entry.getVoteSlots();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfVoteSlots");
        EXPECT_TRUE(entry.hasVoteSlots());
    }

    {
        auto const& expected = auctionSlotValue;
        auto const actualOpt = entry.getAuctionSlot();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAuctionSlot");
        EXPECT_TRUE(entry.hasAuctionSlot());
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
TEST(AMMTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const accountValue = canonical_ACCOUNT();
    auto const lPTokenBalanceValue = canonical_AMOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const asset2Value = canonical_ISSUE();
    auto const ownerNodeValue = canonical_UINT64();

    AMMBuilder builder{
        accountValue,
        lPTokenBalanceValue,
        assetValue,
        asset2Value,
        ownerNodeValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasTradingFee());
    EXPECT_FALSE(entry.getTradingFee().has_value());
    EXPECT_FALSE(entry.hasVoteSlots());
    EXPECT_FALSE(entry.getVoteSlots().has_value());
    EXPECT_FALSE(entry.hasAuctionSlot());
    EXPECT_FALSE(entry.getAuctionSlot().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnID());
    EXPECT_FALSE(entry.getPreviousTxnID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnLgrSeq());
    EXPECT_FALSE(entry.getPreviousTxnLgrSeq().has_value());
}
}
