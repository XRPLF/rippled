// Auto-generated unit tests for ledger entry NFTokenPage


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/NFTokenPage.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(NFTokenPageTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const previousPageMinValue = canonical_UINT256();
    auto const nextPageMinValue = canonical_UINT256();
    auto const nFTokensValue = canonical_ARRAY();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    NFTokenPageBuilder builder{
        nFTokensValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setPreviousPageMin(previousPageMinValue);
    builder.setNextPageMin(nextPageMinValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = nFTokensValue;
        auto const actual = entry.getNFTokens();
        expectEqualField(expected, actual, "sfNFTokens");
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
        auto const& expected = previousPageMinValue;
        auto const actualOpt = entry.getPreviousPageMin();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousPageMin");
        EXPECT_TRUE(entry.hasPreviousPageMin());
    }

    {
        auto const& expected = nextPageMinValue;
        auto const actualOpt = entry.getNextPageMin();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfNextPageMin");
        EXPECT_TRUE(entry.hasNextPageMin());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(NFTokenPageTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const nFTokensValue = canonical_ARRAY();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    NFTokenPageBuilder builder{
        nFTokensValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasPreviousPageMin());
    EXPECT_FALSE(entry.getPreviousPageMin().has_value());
    EXPECT_FALSE(entry.hasNextPageMin());
    EXPECT_FALSE(entry.getNextPageMin().has_value());
}
}
