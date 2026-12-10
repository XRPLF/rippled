// Auto-generated unit tests for ledger entry MPToken


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/MPToken.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(MPTokenTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const accountValue = canonical_ACCOUNT();
    auto const mPTokenIssuanceIDValue = canonical_UINT192();
    auto const mPTAmountValue = canonical_UINT64();
    auto const lockedAmountValue = canonical_UINT64();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const confidentialBalanceInboxValue = canonical_VL();
    auto const confidentialBalanceSpendingValue = canonical_VL();
    auto const confidentialBalanceVersionValue = canonical_UINT32();
    auto const issuerEncryptedBalanceValue = canonical_VL();
    auto const auditorEncryptedBalanceValue = canonical_VL();
    auto const issuerKeyMirrorEpochValue = canonical_UINT32();
    auto const auditorKeyMirrorEpochValue = canonical_UINT32();
    auto const issuerMirrorEncryptionKeyValue = canonical_VL();
    auto const holderEncryptionKeyValue = canonical_VL();
    auto const recoveryKeyValue = canonical_VL();

    MPTokenBuilder builder{
        accountValue,
        mPTokenIssuanceIDValue,
        ownerNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    builder.setMPTAmount(mPTAmountValue);
    builder.setLockedAmount(lockedAmountValue);
    builder.setConfidentialBalanceInbox(confidentialBalanceInboxValue);
    builder.setConfidentialBalanceSpending(confidentialBalanceSpendingValue);
    builder.setConfidentialBalanceVersion(confidentialBalanceVersionValue);
    builder.setIssuerEncryptedBalance(issuerEncryptedBalanceValue);
    builder.setAuditorEncryptedBalance(auditorEncryptedBalanceValue);
    builder.setIssuerKeyMirrorEpoch(issuerKeyMirrorEpochValue);
    builder.setAuditorKeyMirrorEpoch(auditorKeyMirrorEpochValue);
    builder.setIssuerMirrorEncryptionKey(issuerMirrorEncryptionKeyValue);
    builder.setHolderEncryptionKey(holderEncryptionKeyValue);
    builder.setRecoveryKey(recoveryKeyValue);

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
        auto const& expected = mPTokenIssuanceIDValue;
        auto const actual = entry.getMPTokenIssuanceID();
        expectEqualField(expected, actual, "sfMPTokenIssuanceID");
    }

    {
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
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
        auto const& expected = mPTAmountValue;
        auto const actualOpt = entry.getMPTAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMPTAmount");
        EXPECT_TRUE(entry.hasMPTAmount());
    }

    {
        auto const& expected = lockedAmountValue;
        auto const actualOpt = entry.getLockedAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLockedAmount");
        EXPECT_TRUE(entry.hasLockedAmount());
    }

    {
        auto const& expected = confidentialBalanceInboxValue;
        auto const actualOpt = entry.getConfidentialBalanceInbox();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfConfidentialBalanceInbox");
        EXPECT_TRUE(entry.hasConfidentialBalanceInbox());
    }

    {
        auto const& expected = confidentialBalanceSpendingValue;
        auto const actualOpt = entry.getConfidentialBalanceSpending();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfConfidentialBalanceSpending");
        EXPECT_TRUE(entry.hasConfidentialBalanceSpending());
    }

    {
        auto const& expected = confidentialBalanceVersionValue;
        auto const actualOpt = entry.getConfidentialBalanceVersion();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfConfidentialBalanceVersion");
        EXPECT_TRUE(entry.hasConfidentialBalanceVersion());
    }

    {
        auto const& expected = issuerEncryptedBalanceValue;
        auto const actualOpt = entry.getIssuerEncryptedBalance();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIssuerEncryptedBalance");
        EXPECT_TRUE(entry.hasIssuerEncryptedBalance());
    }

    {
        auto const& expected = auditorEncryptedBalanceValue;
        auto const actualOpt = entry.getAuditorEncryptedBalance();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAuditorEncryptedBalance");
        EXPECT_TRUE(entry.hasAuditorEncryptedBalance());
    }

    {
        auto const& expected = issuerKeyMirrorEpochValue;
        auto const actualOpt = entry.getIssuerKeyMirrorEpoch();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIssuerKeyMirrorEpoch");
        EXPECT_TRUE(entry.hasIssuerKeyMirrorEpoch());
    }

    {
        auto const& expected = auditorKeyMirrorEpochValue;
        auto const actualOpt = entry.getAuditorKeyMirrorEpoch();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAuditorKeyMirrorEpoch");
        EXPECT_TRUE(entry.hasAuditorKeyMirrorEpoch());
    }

    {
        auto const& expected = issuerMirrorEncryptionKeyValue;
        auto const actualOpt = entry.getIssuerMirrorEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfIssuerMirrorEncryptionKey");
        EXPECT_TRUE(entry.hasIssuerMirrorEncryptionKey());
    }

    {
        auto const& expected = holderEncryptionKeyValue;
        auto const actualOpt = entry.getHolderEncryptionKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfHolderEncryptionKey");
        EXPECT_TRUE(entry.hasHolderEncryptionKey());
    }

    {
        auto const& expected = recoveryKeyValue;
        auto const actualOpt = entry.getRecoveryKey();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRecoveryKey");
        EXPECT_TRUE(entry.hasRecoveryKey());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(MPTokenTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const accountValue = canonical_ACCOUNT();
    auto const mPTokenIssuanceIDValue = canonical_UINT192();
    auto const ownerNodeValue = canonical_UINT64();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    MPTokenBuilder builder{
        accountValue,
        mPTokenIssuanceIDValue,
        ownerNodeValue,
        previousTxnIDValue,
        previousTxnLgrSeqValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasMPTAmount());
    EXPECT_FALSE(entry.getMPTAmount().has_value());
    EXPECT_FALSE(entry.hasLockedAmount());
    EXPECT_FALSE(entry.getLockedAmount().has_value());
    EXPECT_FALSE(entry.hasConfidentialBalanceInbox());
    EXPECT_FALSE(entry.getConfidentialBalanceInbox().has_value());
    EXPECT_FALSE(entry.hasConfidentialBalanceSpending());
    EXPECT_FALSE(entry.getConfidentialBalanceSpending().has_value());
    EXPECT_FALSE(entry.hasConfidentialBalanceVersion());
    EXPECT_FALSE(entry.getConfidentialBalanceVersion().has_value());
    EXPECT_FALSE(entry.hasIssuerEncryptedBalance());
    EXPECT_FALSE(entry.getIssuerEncryptedBalance().has_value());
    EXPECT_FALSE(entry.hasAuditorEncryptedBalance());
    EXPECT_FALSE(entry.getAuditorEncryptedBalance().has_value());
    EXPECT_FALSE(entry.hasIssuerKeyMirrorEpoch());
    EXPECT_FALSE(entry.getIssuerKeyMirrorEpoch().has_value());
    EXPECT_FALSE(entry.hasAuditorKeyMirrorEpoch());
    EXPECT_FALSE(entry.getAuditorKeyMirrorEpoch().has_value());
    EXPECT_FALSE(entry.hasIssuerMirrorEncryptionKey());
    EXPECT_FALSE(entry.getIssuerMirrorEncryptionKey().has_value());
    EXPECT_FALSE(entry.hasHolderEncryptionKey());
    EXPECT_FALSE(entry.getHolderEncryptionKey().has_value());
    EXPECT_FALSE(entry.hasRecoveryKey());
    EXPECT_FALSE(entry.getRecoveryKey().has_value());
}
}
