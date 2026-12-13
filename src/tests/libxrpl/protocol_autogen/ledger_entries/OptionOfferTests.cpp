// Auto-generated unit tests for ledger entry OptionOffer


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/OptionOffer.h>
#include <xrpl/protocol_autogen/ledger_entries/Ticket.h>

#include <string>

namespace xrpl::ledger_entries {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed for both the
// builder's STObject and the wrapper's SLE.
TEST(OptionOfferTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const strikePriceValue = canonical_AMOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const expirationValue = canonical_UINT32();
    auto const premiumValue = canonical_AMOUNT();
    auto const quantityValue = canonical_UINT32();
    auto const amountValue = canonical_AMOUNT();
    auto const openInterestValue = canonical_UINT32();
    auto const sealedOptionsValue = canonical_ARRAY();
    auto const bookDirectoryValue = canonical_UINT256();
    auto const bookNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    OptionOfferBuilder builder{
        ownerValue,
        ownerNodeValue,
        strikePriceValue,
        assetValue,
        expirationValue,
        premiumValue,
        quantityValue,
        bookDirectoryValue,
        bookNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setAmount(amountValue);
    builder.setOpenInterest(openInterestValue);
    builder.setSealedOptions(sealedOptionsValue);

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
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = strikePriceValue;
        auto const actual = entry.getStrikePrice();
        expectEqualField(expected, actual, "sfStrikePrice");
    }

    {
        auto const& expected = assetValue;
        auto const actual = entry.getAsset();
        expectEqualField(expected, actual, "sfAsset");
    }

    {
        auto const& expected = expirationValue;
        auto const actual = entry.getExpiration();
        expectEqualField(expected, actual, "sfExpiration");
    }

    {
        auto const& expected = premiumValue;
        auto const actual = entry.getPremium();
        expectEqualField(expected, actual, "sfPremium");
    }

    {
        auto const& expected = quantityValue;
        auto const actual = entry.getQuantity();
        expectEqualField(expected, actual, "sfQuantity");
    }

    {
        auto const& expected = bookDirectoryValue;
        auto const actual = entry.getBookDirectory();
        expectEqualField(expected, actual, "sfBookDirectory");
    }

    {
        auto const& expected = bookNodeValue;
        auto const actual = entry.getBookNode();
        expectEqualField(expected, actual, "sfBookNode");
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
        auto const& expected = amountValue;
        auto const actualOpt = entry.getAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAmount");
        EXPECT_TRUE(entry.hasAmount());
    }

    {
        auto const& expected = openInterestValue;
        auto const actualOpt = entry.getOpenInterest();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfOpenInterest");
        EXPECT_TRUE(entry.hasOpenInterest());
    }

    {
        auto const& expected = sealedOptionsValue;
        auto const actualOpt = entry.getSealedOptions();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSealedOptions");
        EXPECT_TRUE(entry.hasSealedOptions());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// 2 & 4) Start from an SLE, set fields directly on it, construct a builder
// from that SLE, build a new wrapper, and verify all fields (and validate()).
TEST(OptionOfferTests, BuilderFromSleRoundTrip)
{
    UInt256 const index{2u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const strikePriceValue = canonical_AMOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const expirationValue = canonical_UINT32();
    auto const premiumValue = canonical_AMOUNT();
    auto const quantityValue = canonical_UINT32();
    auto const amountValue = canonical_AMOUNT();
    auto const openInterestValue = canonical_UINT32();
    auto const sealedOptionsValue = canonical_ARRAY();
    auto const bookDirectoryValue = canonical_UINT256();
    auto const bookNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    auto sle = std::make_shared<SLE>(OptionOffer::entryType, index);

    sle->at(sfOwner) = ownerValue;
    sle->at(sfOwnerNode) = ownerNodeValue;
    sle->at(sfStrikePrice) = strikePriceValue;
    sle->at(sfAsset) = STIssue(sfAsset, assetValue);
    sle->at(sfExpiration) = expirationValue;
    sle->at(sfPremium) = premiumValue;
    sle->at(sfQuantity) = quantityValue;
    sle->at(sfAmount) = amountValue;
    sle->at(sfOpenInterest) = openInterestValue;
    sle->setFieldArray(sfSealedOptions, sealedOptionsValue);
    sle->at(sfBookDirectory) = bookDirectoryValue;
    sle->at(sfBookNode) = bookNodeValue;
    sle->at(sfPreviousTxnID) = previousTxnIDValue;
    sle->at(sfPreviousTxnLgrSeq) = previousTxnLgrSeqValue;

    OptionOfferBuilder builderFromSle{sle};
    EXPECT_TRUE(builderFromSle.validate());

    auto const entryFromBuilder = builderFromSle.build(index);

    OptionOffer entryFromSle{sle};
    EXPECT_TRUE(entryFromBuilder.validate());
    EXPECT_TRUE(entryFromSle.validate());

    {
        auto const& expected = ownerValue;

        auto const fromSle = entryFromSle.getOwner();
        auto const fromBuilder = entryFromBuilder.getOwner();

        expectEqualField(expected, fromSle, "sfOwner");
        expectEqualField(expected, fromBuilder, "sfOwner");
    }

    {
        auto const& expected = ownerNodeValue;

        auto const fromSle = entryFromSle.getOwnerNode();
        auto const fromBuilder = entryFromBuilder.getOwnerNode();

        expectEqualField(expected, fromSle, "sfOwnerNode");
        expectEqualField(expected, fromBuilder, "sfOwnerNode");
    }

    {
        auto const& expected = strikePriceValue;

        auto const fromSle = entryFromSle.getStrikePrice();
        auto const fromBuilder = entryFromBuilder.getStrikePrice();

        expectEqualField(expected, fromSle, "sfStrikePrice");
        expectEqualField(expected, fromBuilder, "sfStrikePrice");
    }

    {
        auto const& expected = assetValue;

        auto const fromSle = entryFromSle.getAsset();
        auto const fromBuilder = entryFromBuilder.getAsset();

        expectEqualField(expected, fromSle, "sfAsset");
        expectEqualField(expected, fromBuilder, "sfAsset");
    }

    {
        auto const& expected = expirationValue;

        auto const fromSle = entryFromSle.getExpiration();
        auto const fromBuilder = entryFromBuilder.getExpiration();

        expectEqualField(expected, fromSle, "sfExpiration");
        expectEqualField(expected, fromBuilder, "sfExpiration");
    }

    {
        auto const& expected = premiumValue;

        auto const fromSle = entryFromSle.getPremium();
        auto const fromBuilder = entryFromBuilder.getPremium();

        expectEqualField(expected, fromSle, "sfPremium");
        expectEqualField(expected, fromBuilder, "sfPremium");
    }

    {
        auto const& expected = quantityValue;

        auto const fromSle = entryFromSle.getQuantity();
        auto const fromBuilder = entryFromBuilder.getQuantity();

        expectEqualField(expected, fromSle, "sfQuantity");
        expectEqualField(expected, fromBuilder, "sfQuantity");
    }

    {
        auto const& expected = bookDirectoryValue;

        auto const fromSle = entryFromSle.getBookDirectory();
        auto const fromBuilder = entryFromBuilder.getBookDirectory();

        expectEqualField(expected, fromSle, "sfBookDirectory");
        expectEqualField(expected, fromBuilder, "sfBookDirectory");
    }

    {
        auto const& expected = bookNodeValue;

        auto const fromSle = entryFromSle.getBookNode();
        auto const fromBuilder = entryFromBuilder.getBookNode();

        expectEqualField(expected, fromSle, "sfBookNode");
        expectEqualField(expected, fromBuilder, "sfBookNode");
    }

    {
        auto const& expected = previousTxnIDValue;

        auto const fromSle = entryFromSle.getPreviousTxnID();
        auto const fromBuilder = entryFromBuilder.getPreviousTxnID();

        expectEqualField(expected, fromSle, "sfPreviousTxnID");
        expectEqualField(expected, fromBuilder, "sfPreviousTxnID");
    }

    {
        auto const& expected = previousTxnLgrSeqValue;

        auto const fromSle = entryFromSle.getPreviousTxnLgrSeq();
        auto const fromBuilder = entryFromBuilder.getPreviousTxnLgrSeq();

        expectEqualField(expected, fromSle, "sfPreviousTxnLgrSeq");
        expectEqualField(expected, fromBuilder, "sfPreviousTxnLgrSeq");
    }

    {
        auto const& expected = amountValue;

        auto const fromSleOpt = entryFromSle.getAmount();
        auto const fromBuilderOpt = entryFromBuilder.getAmount();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAmount");
        expectEqualField(expected, *fromBuilderOpt, "sfAmount");
    }

    {
        auto const& expected = openInterestValue;

        auto const fromSleOpt = entryFromSle.getOpenInterest();
        auto const fromBuilderOpt = entryFromBuilder.getOpenInterest();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfOpenInterest");
        expectEqualField(expected, *fromBuilderOpt, "sfOpenInterest");
    }

    {
        auto const& expected = sealedOptionsValue;

        auto const fromSleOpt = entryFromSle.getSealedOptions();
        auto const fromBuilderOpt = entryFromBuilder.getSealedOptions();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfSealedOptions");
        expectEqualField(expected, *fromBuilderOpt, "sfSealedOptions");
    }

    EXPECT_EQ(entryFromSle.getKey(), index);
    EXPECT_EQ(entryFromBuilder.getKey(), index);
}

// 3) Verify wrapper throws when constructed from wrong ledger entry type.
TEST(OptionOfferTests, WrapperThrowsOnWrongEntryType)
{
    UInt256 const index{3u};

    // Build a valid ledger entry of a different type
    // Ticket requires: Account, OwnerNode, TicketSequence, PreviousTxnID, PreviousTxnLgrSeq
    // Check requires: Account, Destination, SendMax, Sequence, OwnerNode, DestinationNode, PreviousTxnID, PreviousTxnLgrSeq
    TicketBuilder wrongBuilder{
        canonical_ACCOUNT(),
        canonical_UINT64(),
        canonical_UINT32(),
        canonical_UINT256(),
        canonical_UINT32()};
    auto wrongEntry = wrongBuilder.build(index);

    EXPECT_THROW(OptionOffer{wrongEntry.getSle()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong ledger entry type.
TEST(OptionOfferTests, BuilderThrowsOnWrongEntryType)
{
    UInt256 const index{4u};

    // Build a valid ledger entry of a different type
    TicketBuilder wrongBuilder{
        canonical_ACCOUNT(),
        canonical_UINT64(),
        canonical_UINT32(),
        canonical_UINT256(),
        canonical_UINT32()};
    auto wrongEntry = wrongBuilder.build(index);

    EXPECT_THROW(OptionOfferBuilder{wrongEntry.getSle()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(OptionOfferTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const ownerValue = canonical_ACCOUNT();
    auto const ownerNodeValue = canonical_UINT64();
    auto const strikePriceValue = canonical_AMOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const expirationValue = canonical_UINT32();
    auto const premiumValue = canonical_AMOUNT();
    auto const quantityValue = canonical_UINT32();
    auto const bookDirectoryValue = canonical_UINT256();
    auto const bookNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    OptionOfferBuilder builder{
        ownerValue,
        ownerNodeValue,
        strikePriceValue,
        assetValue,
        expirationValue,
        premiumValue,
        quantityValue,
        bookDirectoryValue,
        bookNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasAmount());
    EXPECT_FALSE(entry.getAmount().has_value());
    EXPECT_FALSE(entry.hasOpenInterest());
    EXPECT_FALSE(entry.getOpenInterest().has_value());
    EXPECT_FALSE(entry.hasSealedOptions());
    EXPECT_FALSE(entry.getSealedOptions().has_value());
}
}
