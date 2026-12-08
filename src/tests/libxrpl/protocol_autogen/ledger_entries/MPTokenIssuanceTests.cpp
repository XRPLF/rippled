// Auto-generated unit tests for ledger entry MPTokenIssuance


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/MPTokenIssuance.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(MPTokenIssuanceTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const issuerValue = canonical_ACCOUNT();
    auto const sequenceValue = canonical_UINT32();
    auto const transferFeeValue = canonical_UINT16();
    auto const ownerNodeValue = canonical_UINT64();
    auto const assetScaleValue = canonical_UINT8();
    auto const maximumAmountValue = canonical_UINT64();
    auto const outstandingAmountValue = canonical_UINT64();
    auto const lockedAmountValue = canonical_UINT64();
    auto const mPTokenMetadataValue = canonical_VL();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const domainIDValue = canonical_UINT256();
    auto const immutableFlagsValue = canonical_UINT32();
    auto const referenceHoldingValue = canonical_UINT256();
    auto const issuerEncryptionKeyValue = canonical_VL();
    auto const auditorEncryptionKeyValue = canonical_VL();
    auto const issuerKeyEpochValue = canonical_UINT32();
    auto const auditorKeyEpochValue = canonical_UINT32();
    auto const initialIssuerEncryptionKeyValue = canonical_VL();
    auto const confidentialOutstandingAmountValue = canonical_UINT64();

    MPTokenIssuanceBuilder builder{
        issuerValue,
        sequenceValue,
        ownerNodeValue,
        outstandingAmountValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setTransferFee(transferFeeValue);
    builder.setAssetScale(assetScaleValue);
    builder.setMaximumAmount(maximumAmountValue);
    builder.setLockedAmount(lockedAmountValue);
    builder.setMPTokenMetadata(mPTokenMetadataValue);
    builder.setDomainID(domainIDValue);
    builder.setImmutableFlags(immutableFlagsValue);
    builder.setReferenceHolding(referenceHoldingValue);
    builder.setIssuerEncryptionKey(issuerEncryptionKeyValue);
    builder.setAuditorEncryptionKey(auditorEncryptionKeyValue);
    builder.setIssuerKeyEpoch(issuerKeyEpochValue);
    builder.setAuditorKeyEpoch(auditorKeyEpochValue);
    builder.setInitialIssuerEncryptionKey(initialIssuerEncryptionKeyValue);
    builder.setConfidentialOutstandingAmount(confidentialOutstandingAmountValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = issuerValue;
        auto const actual = entry.getIssuer();
        expectEqualField(expected, actual, "sfIssuer");
    }

    {
        auto const& expected = sequenceValue;
        auto const actual = entry.getSequence();
        expectEqualField(expected, actual, "sfSequence");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = outstandingAmountValue;
        auto const actual = entry.getOutstandingAmount();
        expectEqualField(expected, actual, "sfOutstandingAmount");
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
        auto const& expected = transferFeeValue;
        auto const actualOpt = entry.getTransferFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTransferFee");
        EXPECT_TRUE(entry.hasTransferFee());
    }

    {
        auto const& expected = assetScaleValue;
        auto const actualOpt = entry.getAssetScale();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAssetScale");
        EXPECT_TRUE(entry.hasAssetScale());
    }

    {
        auto const& expected = maximumAmountValue;
        auto const actualOpt = entry.getMaximumAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMaximumAmount");
        EXPECT_TRUE(entry.hasMaximumAmount());
    }

    {
        auto const& expected = lockedAmountValue;
        auto const actualOpt = entry.getLockedAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLockedAmount");
        EXPECT_TRUE(entry.hasLockedAmount());
    }

    {
        auto const& expected = mPTokenMetadataValue;
        auto const actualOpt = entry.getMPTokenMetadata();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMPTokenMetadata");
        EXPECT_TRUE(entry.hasMPTokenMetadata());
    }

    {
        auto const& expected = domainIDValue;
        auto const actualOpt = entry.getDomainID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDomainID");
        EXPECT_TRUE(entry.hasDomainID());
    }

    {
        auto const& expected = immutableFlagsValue;
        auto const actualOpt = entry.getImmutableFlags();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfImmutableFlags");
        EXPECT_TRUE(entry.hasImmutableFlags());
    }

    {
        auto const& expected = referenceHoldingValue;
        auto const actualOpt = entry.getReferenceHolding();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfReferenceHolding");
        EXPECT_TRUE(entry.hasReferenceHolding());
    }

    {
        auto const& expected = issuerEncryptionKeyValue;
        auto const actualOpt = entry.getIssuerEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIssuerEncryptionKey");
        EXPECT_TRUE(entry.hasIssuerEncryptionKey());
    }

    {
        auto const& expected = auditorEncryptionKeyValue;
        auto const actualOpt = entry.getAuditorEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAuditorEncryptionKey");
        EXPECT_TRUE(entry.hasAuditorEncryptionKey());
    }

    {
        auto const& expected = issuerKeyEpochValue;
        auto const actualOpt = entry.getIssuerKeyEpoch();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIssuerKeyEpoch");
        EXPECT_TRUE(entry.hasIssuerKeyEpoch());
    }

    {
        auto const& expected = auditorKeyEpochValue;
        auto const actualOpt = entry.getAuditorKeyEpoch();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAuditorKeyEpoch");
        EXPECT_TRUE(entry.hasAuditorKeyEpoch());
    }

    {
        auto const& expected = initialIssuerEncryptionKeyValue;
        auto const actualOpt = entry.getInitialIssuerEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfInitialIssuerEncryptionKey");
        EXPECT_TRUE(entry.hasInitialIssuerEncryptionKey());
    }

    {
        auto const& expected = confidentialOutstandingAmountValue;
        auto const actualOpt = entry.getConfidentialOutstandingAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfConfidentialOutstandingAmount");
        EXPECT_TRUE(entry.hasConfidentialOutstandingAmount());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(MPTokenIssuanceTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const issuerValue = canonical_ACCOUNT();
    auto const sequenceValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const outstandingAmountValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    MPTokenIssuanceBuilder builder{
        issuerValue,
        sequenceValue,
        ownerNodeValue,
        outstandingAmountValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasTransferFee());
    EXPECT_FALSE(entry.getTransferFee().has_value());
    EXPECT_FALSE(entry.hasAssetScale());
    EXPECT_FALSE(entry.getAssetScale().has_value());
    EXPECT_FALSE(entry.hasMaximumAmount());
    EXPECT_FALSE(entry.getMaximumAmount().has_value());
    EXPECT_FALSE(entry.hasLockedAmount());
    EXPECT_FALSE(entry.getLockedAmount().has_value());
    EXPECT_FALSE(entry.hasMPTokenMetadata());
    EXPECT_FALSE(entry.getMPTokenMetadata().has_value());
    EXPECT_FALSE(entry.hasDomainID());
    EXPECT_FALSE(entry.getDomainID().has_value());
    EXPECT_FALSE(entry.hasImmutableFlags());
    EXPECT_FALSE(entry.getImmutableFlags().has_value());
    EXPECT_FALSE(entry.hasReferenceHolding());
    EXPECT_FALSE(entry.getReferenceHolding().has_value());
    EXPECT_FALSE(entry.hasIssuerEncryptionKey());
    EXPECT_FALSE(entry.getIssuerEncryptionKey().has_value());
    EXPECT_FALSE(entry.hasAuditorEncryptionKey());
    EXPECT_FALSE(entry.getAuditorEncryptionKey().has_value());
    EXPECT_FALSE(entry.hasIssuerKeyEpoch());
    EXPECT_FALSE(entry.getIssuerKeyEpoch().has_value());
    EXPECT_FALSE(entry.hasAuditorKeyEpoch());
    EXPECT_FALSE(entry.getAuditorKeyEpoch().has_value());
    EXPECT_FALSE(entry.hasInitialIssuerEncryptionKey());
    EXPECT_FALSE(entry.getInitialIssuerEncryptionKey().has_value());
    EXPECT_FALSE(entry.hasConfidentialOutstandingAmount());
    EXPECT_FALSE(entry.getConfidentialOutstandingAmount().has_value());
}
}
