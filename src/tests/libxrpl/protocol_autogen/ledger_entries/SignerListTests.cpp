// Auto-generated unit tests for ledger entry SignerList


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/SignerList.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(SignerListTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const signerQuorumValue = canonical_UINT32();
    auto const signerEntriesValue = canonical_ARRAY();
    auto const signerListIDValue = canonical_UINT32();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    SignerListBuilder builder{
        ownerNodeValue,
        signerQuorumValue,
        signerEntriesValue,
        signerListIDValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setOwner(ownerValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = signerQuorumValue;
        auto const actual = entry.getSignerQuorum();
        expectEqualField(expected, actual, "sfSignerQuorum");
    }

    {
        auto const& expected = signerEntriesValue;
        auto const actual = entry.getSignerEntries();
        expectEqualField(expected, actual, "sfSignerEntries");
    }

    {
        auto const& expected = signerListIDValue;
        auto const actual = entry.getSignerListID();
        expectEqualField(expected, actual, "sfSignerListID");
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
        auto const& expected = ownerValue;
        auto const actualOpt = entry.getOwner();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfOwner");
        EXPECT_TRUE(entry.hasOwner());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(SignerListTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const ownerNodeValue = canonical_UINT64();
    auto const signerQuorumValue = canonical_UINT32();
    auto const signerEntriesValue = canonical_ARRAY();
    auto const signerListIDValue = canonical_UINT32();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    SignerListBuilder builder{
        ownerNodeValue,
        signerQuorumValue,
        signerEntriesValue,
        signerListIDValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasOwner());
    EXPECT_FALSE(entry.getOwner().has_value());
}
}
