// Auto-generated unit tests for ledger entry NFTokenOffer


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/NFTokenOffer.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(NFTokenOfferTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const nFTokenIDValue = canonical_UINT256();
    auto const amountValue = canonical_AMOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const nFTokenOfferNodeValue = canonical_UINT64();
    auto const destinationValue = canonical_ACCOUNT();
    auto const expirationValue = canonical_UINT32();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    NFTokenOfferBuilder builder{
        ownerValue,
        nFTokenIDValue,
        amountValue,
        ownerNodeValue,
        nFTokenOfferNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setDestination(destinationValue);
    builder.setExpiration(expirationValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = ownerValue;
        auto const actual = entry.getOwner();
        expectEqualField(expected, actual, "sfOwner");
    }

    {
        auto const& expected = nFTokenIDValue;
        auto const actual = entry.getNFTokenID();
        expectEqualField(expected, actual, "sfNFTokenID");
    }

    {
        auto const& expected = amountValue;
        auto const actual = entry.getAmount();
        expectEqualField(expected, actual, "sfAmount");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = nFTokenOfferNodeValue;
        auto const actual = entry.getNFTokenOfferNode();
        expectEqualField(expected, actual, "sfNFTokenOfferNode");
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
        auto const& expected = destinationValue;
        auto const actualOpt = entry.getDestination();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDestination");
        EXPECT_TRUE(entry.hasDestination());
    }

    {
        auto const& expected = expirationValue;
        auto const actualOpt = entry.getExpiration();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfExpiration");
        EXPECT_TRUE(entry.hasExpiration());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(NFTokenOfferTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const nFTokenIDValue = canonical_UINT256();
    auto const amountValue = canonical_AMOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const nFTokenOfferNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    NFTokenOfferBuilder builder{
        ownerValue,
        nFTokenIDValue,
        amountValue,
        ownerNodeValue,
        nFTokenOfferNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasDestination());
    EXPECT_FALSE(entry.getDestination().has_value());
    EXPECT_FALSE(entry.hasExpiration());
    EXPECT_FALSE(entry.getExpiration().has_value());
}
}
