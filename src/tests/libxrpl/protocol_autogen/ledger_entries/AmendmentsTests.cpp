// Auto-generated unit tests for ledger entry Amendments


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Amendments.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(AmendmentsTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const amendmentsValue = canonical_VECTOR256();
    auto const majoritiesValue = canonical_ARRAY();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    AmendmentsBuilder builder{
    };

    builder.setAmendments(amendmentsValue);
    builder.setMajorities(majoritiesValue);
    builder.setPreviousTxnID(previousTxnIDValue);
    builder.setPreviousTxnLgrSeq(previousTxnLgrSeqValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = amendmentsValue;
        auto const actualOpt = entry.getAmendments();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAmendments");
        EXPECT_TRUE(entry.hasAmendments());
    }

    {
        auto const& expected = majoritiesValue;
        auto const actualOpt = entry.getMajorities();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMajorities");
        EXPECT_TRUE(entry.hasMajorities());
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
TEST(AmendmentsTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};


    AmendmentsBuilder builder{
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasAmendments());
    EXPECT_FALSE(entry.getAmendments().has_value());
    EXPECT_FALSE(entry.hasMajorities());
    EXPECT_FALSE(entry.getMajorities().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnID());
    EXPECT_FALSE(entry.getPreviousTxnID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnLgrSeq());
    EXPECT_FALSE(entry.getPreviousTxnLgrSeq().has_value());
}
}
