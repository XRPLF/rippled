// Auto-generated unit tests for ledger entry MPToken


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/MPToken.h>
#include <xrpl/protocol_autogen/ledger_entries/Ticket.h>

#include <string>

namespace xrpl::ledger_entries {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed for both the
// builder's STObject and the wrapper's SLE.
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
    auto const confidentialAddsValue = canonical_UINT8();
    auto const issuerEncryptedBalanceValue = canonical_VL();
    auto const auditorEncryptedBalanceValue = canonical_VL();
    auto const issuerKeyMirrorEpochValue = canonical_UINT32();
    auto const auditorKeyMirrorEpochValue = canonical_UINT32();
    auto const issuerMirrorEncryptionKeyValue = canonical_VL();
    auto const holderEncryptionKeyValue = canonical_VL();
    auto const recoveryKeyValue = canonical_VL();
    auto const redemptionAfterValue = canonical_UINT32();
    auto const firewallLimitValue = canonical_OBJECT();
    auto const voteLockedAmountValue = canonical_UINT64();
    auto const ballotIDValue = canonical_UINT256();
    auto const couponAccruedValue = canonical_AMOUNT();
    auto const couponIndexValue = canonical_AMOUNT();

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
    builder.setConfidentialAdds(confidentialAddsValue);
    builder.setIssuerEncryptedBalance(issuerEncryptedBalanceValue);
    builder.setAuditorEncryptedBalance(auditorEncryptedBalanceValue);
    builder.setIssuerKeyMirrorEpoch(issuerKeyMirrorEpochValue);
    builder.setAuditorKeyMirrorEpoch(auditorKeyMirrorEpochValue);
    builder.setIssuerMirrorEncryptionKey(issuerMirrorEncryptionKeyValue);
    builder.setHolderEncryptionKey(holderEncryptionKeyValue);
    builder.setRecoveryKey(recoveryKeyValue);
    builder.setRedemptionAfter(redemptionAfterValue);
    builder.setFirewallLimit(firewallLimitValue);
    builder.setVoteLockedAmount(voteLockedAmountValue);
    builder.setBallotID(ballotIDValue);
    builder.setCouponAccrued(couponAccruedValue);
    builder.setCouponIndex(couponIndexValue);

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
        auto const& expected = confidentialAddsValue;
        auto const actualOpt = entry.getConfidentialAdds();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfConfidentialAdds");
        EXPECT_TRUE(entry.hasConfidentialAdds());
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

    {
        auto const& expected = redemptionAfterValue;
        auto const actualOpt = entry.getRedemptionAfter();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRedemptionAfter");
        EXPECT_TRUE(entry.hasRedemptionAfter());
    }

    {
        auto const& expected = firewallLimitValue;
        auto const actualOpt = entry.getFirewallLimit();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfFirewallLimit");
        EXPECT_TRUE(entry.hasFirewallLimit());
    }

    {
        auto const& expected = voteLockedAmountValue;
        auto const actualOpt = entry.getVoteLockedAmount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfVoteLockedAmount");
        EXPECT_TRUE(entry.hasVoteLockedAmount());
    }

    {
        auto const& expected = ballotIDValue;
        auto const actualOpt = entry.getBallotID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfBallotID");
        EXPECT_TRUE(entry.hasBallotID());
    }

    {
        auto const& expected = couponAccruedValue;
        auto const actualOpt = entry.getCouponAccrued();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfCouponAccrued");
        EXPECT_TRUE(entry.hasCouponAccrued());
    }

    {
        auto const& expected = couponIndexValue;
        auto const actualOpt = entry.getCouponIndex();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfCouponIndex");
        EXPECT_TRUE(entry.hasCouponIndex());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// 2 & 4) Start from an SLE, set fields directly on it, construct a builder
// from that SLE, build a new wrapper, and verify all fields (and validate()).
TEST(MPTokenTests, BuilderFromSleRoundTrip)
{
    UInt256 const index{2u};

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
    auto const confidentialAddsValue = canonical_UINT8();
    auto const issuerEncryptedBalanceValue = canonical_VL();
    auto const auditorEncryptedBalanceValue = canonical_VL();
    auto const issuerKeyMirrorEpochValue = canonical_UINT32();
    auto const auditorKeyMirrorEpochValue = canonical_UINT32();
    auto const issuerMirrorEncryptionKeyValue = canonical_VL();
    auto const holderEncryptionKeyValue = canonical_VL();
    auto const recoveryKeyValue = canonical_VL();
    auto const redemptionAfterValue = canonical_UINT32();
    auto const firewallLimitValue = canonical_OBJECT();
    auto const voteLockedAmountValue = canonical_UINT64();
    auto const ballotIDValue = canonical_UINT256();
    auto const couponAccruedValue = canonical_AMOUNT();
    auto const couponIndexValue = canonical_AMOUNT();

    auto sle = std::make_shared<SLE>(MPToken::entryType, index);

    sle->at(sfAccount) = accountValue;
    sle->at(sfMPTokenIssuanceID) = mPTokenIssuanceIDValue;
    sle->at(sfMPTAmount) = mPTAmountValue;
    sle->at(sfLockedAmount) = lockedAmountValue;
    sle->at(sfOwnerNode) = ownerNodeValue;
    sle->at(sfPreviousTxnID) = previousTxnIDValue;
    sle->at(sfPreviousTxnLgrSeq) = previousTxnLgrSeqValue;
    sle->at(sfConfidentialBalanceInbox) = confidentialBalanceInboxValue;
    sle->at(sfConfidentialBalanceSpending) = confidentialBalanceSpendingValue;
    sle->at(sfConfidentialBalanceVersion) = confidentialBalanceVersionValue;
    sle->at(sfConfidentialAdds) = confidentialAddsValue;
    sle->at(sfIssuerEncryptedBalance) = issuerEncryptedBalanceValue;
    sle->at(sfAuditorEncryptedBalance) = auditorEncryptedBalanceValue;
    sle->at(sfIssuerKeyMirrorEpoch) = issuerKeyMirrorEpochValue;
    sle->at(sfAuditorKeyMirrorEpoch) = auditorKeyMirrorEpochValue;
    sle->at(sfIssuerMirrorEncryptionKey) = issuerMirrorEncryptionKeyValue;
    sle->at(sfHolderEncryptionKey) = holderEncryptionKeyValue;
    sle->at(sfRecoveryKey) = recoveryKeyValue;
    sle->at(sfRedemptionAfter) = redemptionAfterValue;
    sle->setFieldObject(sfFirewallLimit, firewallLimitValue);
    sle->at(sfVoteLockedAmount) = voteLockedAmountValue;
    sle->at(sfBallotID) = ballotIDValue;
    sle->at(sfCouponAccrued) = couponAccruedValue;
    sle->at(sfCouponIndex) = couponIndexValue;

    MPTokenBuilder builderFromSle{sle};
    EXPECT_TRUE(builderFromSle.validate());

    auto const entryFromBuilder = builderFromSle.build(index);

    MPToken entryFromSle{sle};
    EXPECT_TRUE(entryFromBuilder.validate());
    EXPECT_TRUE(entryFromSle.validate());

    {
        auto const& expected = accountValue;

        auto const fromSle = entryFromSle.getAccount();
        auto const fromBuilder = entryFromBuilder.getAccount();

        expectEqualField(expected, fromSle, "sfAccount");
        expectEqualField(expected, fromBuilder, "sfAccount");
    }

    {
        auto const& expected = mPTokenIssuanceIDValue;

        auto const fromSle = entryFromSle.getMPTokenIssuanceID();
        auto const fromBuilder = entryFromBuilder.getMPTokenIssuanceID();

        expectEqualField(expected, fromSle, "sfMPTokenIssuanceID");
        expectEqualField(expected, fromBuilder, "sfMPTokenIssuanceID");
    }

    {
        auto const& expected = ownerNodeValue;

        auto const fromSle = entryFromSle.getOwnerNode();
        auto const fromBuilder = entryFromBuilder.getOwnerNode();

        expectEqualField(expected, fromSle, "sfOwnerNode");
        expectEqualField(expected, fromBuilder, "sfOwnerNode");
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
        auto const& expected = mPTAmountValue;

        auto const fromSleOpt = entryFromSle.getMPTAmount();
        auto const fromBuilderOpt = entryFromBuilder.getMPTAmount();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfMPTAmount");
        expectEqualField(expected, *fromBuilderOpt, "sfMPTAmount");
    }

    {
        auto const& expected = lockedAmountValue;

        auto const fromSleOpt = entryFromSle.getLockedAmount();
        auto const fromBuilderOpt = entryFromBuilder.getLockedAmount();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfLockedAmount");
        expectEqualField(expected, *fromBuilderOpt, "sfLockedAmount");
    }

    {
        auto const& expected = confidentialBalanceInboxValue;

        auto const fromSleOpt = entryFromSle.getConfidentialBalanceInbox();
        auto const fromBuilderOpt = entryFromBuilder.getConfidentialBalanceInbox();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfConfidentialBalanceInbox");
        expectEqualField(expected, *fromBuilderOpt, "sfConfidentialBalanceInbox");
    }

    {
        auto const& expected = confidentialBalanceSpendingValue;

        auto const fromSleOpt = entryFromSle.getConfidentialBalanceSpending();
        auto const fromBuilderOpt = entryFromBuilder.getConfidentialBalanceSpending();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfConfidentialBalanceSpending");
        expectEqualField(expected, *fromBuilderOpt, "sfConfidentialBalanceSpending");
    }

    {
        auto const& expected = confidentialBalanceVersionValue;

        auto const fromSleOpt = entryFromSle.getConfidentialBalanceVersion();
        auto const fromBuilderOpt = entryFromBuilder.getConfidentialBalanceVersion();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfConfidentialBalanceVersion");
        expectEqualField(expected, *fromBuilderOpt, "sfConfidentialBalanceVersion");
    }

    {
        auto const& expected = confidentialAddsValue;

        auto const fromSleOpt = entryFromSle.getConfidentialAdds();
        auto const fromBuilderOpt = entryFromBuilder.getConfidentialAdds();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfConfidentialAdds");
        expectEqualField(expected, *fromBuilderOpt, "sfConfidentialAdds");
    }

    {
        auto const& expected = issuerEncryptedBalanceValue;

        auto const fromSleOpt = entryFromSle.getIssuerEncryptedBalance();
        auto const fromBuilderOpt = entryFromBuilder.getIssuerEncryptedBalance();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfIssuerEncryptedBalance");
        expectEqualField(expected, *fromBuilderOpt, "sfIssuerEncryptedBalance");
    }

    {
        auto const& expected = auditorEncryptedBalanceValue;

        auto const fromSleOpt = entryFromSle.getAuditorEncryptedBalance();
        auto const fromBuilderOpt = entryFromBuilder.getAuditorEncryptedBalance();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAuditorEncryptedBalance");
        expectEqualField(expected, *fromBuilderOpt, "sfAuditorEncryptedBalance");
    }

    {
        auto const& expected = issuerKeyMirrorEpochValue;

        auto const fromSleOpt = entryFromSle.getIssuerKeyMirrorEpoch();
        auto const fromBuilderOpt = entryFromBuilder.getIssuerKeyMirrorEpoch();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfIssuerKeyMirrorEpoch");
        expectEqualField(expected, *fromBuilderOpt, "sfIssuerKeyMirrorEpoch");
    }

    {
        auto const& expected = auditorKeyMirrorEpochValue;

        auto const fromSleOpt = entryFromSle.getAuditorKeyMirrorEpoch();
        auto const fromBuilderOpt = entryFromBuilder.getAuditorKeyMirrorEpoch();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAuditorKeyMirrorEpoch");
        expectEqualField(expected, *fromBuilderOpt, "sfAuditorKeyMirrorEpoch");
    }

    {
        auto const& expected = issuerMirrorEncryptionKeyValue;

        auto const fromSleOpt = entryFromSle.getIssuerMirrorEncryptionKey();
        auto const fromBuilderOpt = entryFromBuilder.getIssuerMirrorEncryptionKey();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfIssuerMirrorEncryptionKey");
        expectEqualField(expected, *fromBuilderOpt, "sfIssuerMirrorEncryptionKey");
    }

    {
        auto const& expected = holderEncryptionKeyValue;

        auto const fromSleOpt = entryFromSle.getHolderEncryptionKey();
        auto const fromBuilderOpt = entryFromBuilder.getHolderEncryptionKey();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfHolderEncryptionKey");
        expectEqualField(expected, *fromBuilderOpt, "sfHolderEncryptionKey");
    }

    {
        auto const& expected = recoveryKeyValue;

        auto const fromSleOpt = entryFromSle.getRecoveryKey();
        auto const fromBuilderOpt = entryFromBuilder.getRecoveryKey();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfRecoveryKey");
        expectEqualField(expected, *fromBuilderOpt, "sfRecoveryKey");
    }

    {
        auto const& expected = redemptionAfterValue;

        auto const fromSleOpt = entryFromSle.getRedemptionAfter();
        auto const fromBuilderOpt = entryFromBuilder.getRedemptionAfter();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfRedemptionAfter");
        expectEqualField(expected, *fromBuilderOpt, "sfRedemptionAfter");
    }

    {
        auto const& expected = firewallLimitValue;

        auto const fromSleOpt = entryFromSle.getFirewallLimit();
        auto const fromBuilderOpt = entryFromBuilder.getFirewallLimit();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfFirewallLimit");
        expectEqualField(expected, *fromBuilderOpt, "sfFirewallLimit");
    }

    {
        auto const& expected = voteLockedAmountValue;

        auto const fromSleOpt = entryFromSle.getVoteLockedAmount();
        auto const fromBuilderOpt = entryFromBuilder.getVoteLockedAmount();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfVoteLockedAmount");
        expectEqualField(expected, *fromBuilderOpt, "sfVoteLockedAmount");
    }

    {
        auto const& expected = ballotIDValue;

        auto const fromSleOpt = entryFromSle.getBallotID();
        auto const fromBuilderOpt = entryFromBuilder.getBallotID();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfBallotID");
        expectEqualField(expected, *fromBuilderOpt, "sfBallotID");
    }

    {
        auto const& expected = couponAccruedValue;

        auto const fromSleOpt = entryFromSle.getCouponAccrued();
        auto const fromBuilderOpt = entryFromBuilder.getCouponAccrued();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfCouponAccrued");
        expectEqualField(expected, *fromBuilderOpt, "sfCouponAccrued");
    }

    {
        auto const& expected = couponIndexValue;

        auto const fromSleOpt = entryFromSle.getCouponIndex();
        auto const fromBuilderOpt = entryFromBuilder.getCouponIndex();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfCouponIndex");
        expectEqualField(expected, *fromBuilderOpt, "sfCouponIndex");
    }

    EXPECT_EQ(entryFromSle.getKey(), index);
    EXPECT_EQ(entryFromBuilder.getKey(), index);
}

// 3) Verify wrapper throws when constructed from wrong ledger entry type.
TEST(MPTokenTests, WrapperThrowsOnWrongEntryType)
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

    EXPECT_THROW(MPToken{wrongEntry.getSle()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong ledger entry type.
TEST(MPTokenTests, BuilderThrowsOnWrongEntryType)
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

    EXPECT_THROW(MPTokenBuilder{wrongEntry.getSle()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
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
    EXPECT_FALSE(entry.hasConfidentialAdds());
    EXPECT_FALSE(entry.getConfidentialAdds().has_value());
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
    EXPECT_FALSE(entry.hasRedemptionAfter());
    EXPECT_FALSE(entry.getRedemptionAfter().has_value());
    EXPECT_FALSE(entry.hasFirewallLimit());
    EXPECT_FALSE(entry.getFirewallLimit().has_value());
    EXPECT_FALSE(entry.hasVoteLockedAmount());
    EXPECT_FALSE(entry.getVoteLockedAmount().has_value());
    EXPECT_FALSE(entry.hasBallotID());
    EXPECT_FALSE(entry.getBallotID().has_value());
    EXPECT_FALSE(entry.hasCouponAccrued());
    EXPECT_FALSE(entry.getCouponAccrued().has_value());
    EXPECT_FALSE(entry.hasCouponIndex());
    EXPECT_FALSE(entry.getCouponIndex().has_value());
}
}
