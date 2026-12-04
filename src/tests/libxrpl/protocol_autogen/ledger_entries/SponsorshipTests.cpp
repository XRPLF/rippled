// Auto-generated unit tests for ledger entry Sponsorship


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Sponsorship.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(SponsorshipTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const ownerValue = canonical_ACCOUNT();
    auto const sponseeValue = canonical_ACCOUNT();
    auto const feeAmountValue = canonical_AMOUNT();
    auto const maxFeeValue = canonical_AMOUNT();
    auto const remainingOwnerCountValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const sponseeNodeValue = canonical_UINT64();

    SponsorshipBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        ownerValue,
        sponseeValue,
        ownerNodeValue,
        sponseeNodeValue
    };

    builder.setFeeAmount(feeAmountValue);
    builder.setMaxFee(maxFeeValue);
    builder.setRemainingOwnerCount(remainingOwnerCountValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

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
        auto const& expected = ownerValue;
        auto const actual = entry.getOwner();
        expectEqualField(expected, actual, "sfOwner");
    }

    {
        auto const& expected = sponseeValue;
        auto const actual = entry.getSponsee();
        expectEqualField(expected, actual, "sfSponsee");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = sponseeNodeValue;
        auto const actual = entry.getSponseeNode();
        expectEqualField(expected, actual, "sfSponseeNode");
    }

    {
        auto const& expected = feeAmountValue;
        auto const actualOpt = entry.getFeeAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfFeeAmount");
        EXPECT_TRUE(entry.hasFeeAmount());
    }

    {
        auto const& expected = maxFeeValue;
        auto const actualOpt = entry.getMaxFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMaxFee");
        EXPECT_TRUE(entry.hasMaxFee());
    }

    {
        auto const& expected = remainingOwnerCountValue;
        auto const actualOpt = entry.getRemainingOwnerCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRemainingOwnerCount");
        EXPECT_TRUE(entry.hasRemainingOwnerCount());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(SponsorshipTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const ownerValue = canonical_ACCOUNT();
    auto const sponseeValue = canonical_ACCOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const sponseeNodeValue = canonical_UINT64();

    SponsorshipBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        ownerValue,
        sponseeValue,
        ownerNodeValue,
        sponseeNodeValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasFeeAmount());
    EXPECT_FALSE(entry.getFeeAmount().has_value());
    EXPECT_FALSE(entry.hasMaxFee());
    EXPECT_FALSE(entry.getMaxFee().has_value());
    EXPECT_FALSE(entry.hasRemainingOwnerCount());
    EXPECT_FALSE(entry.getRemainingOwnerCount().has_value());
}
}
