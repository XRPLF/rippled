// Auto-generated unit tests for ledger entry Vault


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Vault.h>
#include <xrpl/protocol_autogen/ledger_entries/Ticket.h>

#include <string>

namespace xrpl::ledger_entries {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed for both the
// builder's STObject and the wrapper's SLE.
TEST(VaultTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const sequenceValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const ownerValue = canonical_ACCOUNT();
    auto const accountValue = canonical_ACCOUNT();
    auto const dataValue = canonical_VL();
    auto const assetValue = canonical_ISSUE();
    auto const assetsTotalValue = canonical_NUMBER();
    auto const assetsAvailableValue = canonical_NUMBER();
    auto const assetsMaximumValue = canonical_NUMBER();
    auto const lossUnrealizedValue = canonical_NUMBER();
    auto const yieldUnrealizedValue = canonical_NUMBER();
    auto const assetsDeployedValue = canonical_NUMBER();
    auto const unearnedInterestValue = canonical_NUMBER();
    auto const accrualRateValue = canonical_NUMBER();
    auto const accrualAnchorValue = canonical_NUMBER();
    auto const shareMPTIDValue = canonical_UINT192();
    auto const withdrawalPolicyValue = canonical_UINT8();
    auto const accountingMethodValue = canonical_UINT8();
    auto const scaleValue = canonical_UINT8();
    auto const lEVersionValue = canonical_UINT8();
    auto const vaultKindValue = canonical_UINT8();
    auto const subscriptionDateValue = canonical_UINT32();
    auto const redemptionDateValue = canonical_UINT32();
    auto const dealingIntervalValue = canonical_UINT32();
    auto const dealingWindowValue = canonical_UINT32();
    auto const struckPriceValue = canonical_NUMBER();
    auto const struckDepositPriceValue = canonical_NUMBER();
    auto const struckUntilValue = canonical_UINT32();
    auto const depositFeeValue = canonical_UINT32();
    auto const redemptionFeeValue = canonical_UINT32();
    auto const redemptionPeriodValue = canonical_UINT32();
    auto const tranchesValue = canonical_ARRAY();
    auto const trancheAccrualTimeValue = canonical_UINT32();
    auto const managedPositionCountValue = canonical_UINT32();
    auto const markHaltUntilValue = canonical_UINT32();

    VaultBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        sequenceValue,
        ownerNodeValue,
        ownerValue,
        accountValue,
        assetValue,
        shareMPTIDValue,
        withdrawalPolicyValue
    };

    builder.setData(dataValue);
    builder.setAssetsTotal(assetsTotalValue);
    builder.setAssetsAvailable(assetsAvailableValue);
    builder.setAssetsMaximum(assetsMaximumValue);
    builder.setLossUnrealized(lossUnrealizedValue);
    builder.setYieldUnrealized(yieldUnrealizedValue);
    builder.setAssetsDeployed(assetsDeployedValue);
    builder.setUnearnedInterest(unearnedInterestValue);
    builder.setAccrualRate(accrualRateValue);
    builder.setAccrualAnchor(accrualAnchorValue);
    builder.setAccountingMethod(accountingMethodValue);
    builder.setScale(scaleValue);
    builder.setLEVersion(lEVersionValue);
    builder.setVaultKind(vaultKindValue);
    builder.setSubscriptionDate(subscriptionDateValue);
    builder.setRedemptionDate(redemptionDateValue);
    builder.setDealingInterval(dealingIntervalValue);
    builder.setDealingWindow(dealingWindowValue);
    builder.setStruckPrice(struckPriceValue);
    builder.setStruckDepositPrice(struckDepositPriceValue);
    builder.setStruckUntil(struckUntilValue);
    builder.setDepositFee(depositFeeValue);
    builder.setRedemptionFee(redemptionFeeValue);
    builder.setRedemptionPeriod(redemptionPeriodValue);
    builder.setTranches(tranchesValue);
    builder.setTrancheAccrualTime(trancheAccrualTimeValue);
    builder.setManagedPositionCount(managedPositionCountValue);
    builder.setMarkHaltUntil(markHaltUntilValue);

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
        auto const& expected = ownerValue;
        auto const actual = entry.getOwner();
        expectEqualField(expected, actual, "sfOwner");
    }

    {
        auto const& expected = accountValue;
        auto const actual = entry.getAccount();
        expectEqualField(expected, actual, "sfAccount");
    }

    {
        auto const& expected = assetValue;
        auto const actual = entry.getAsset();
        expectEqualField(expected, actual, "sfAsset");
    }

    {
        auto const& expected = shareMPTIDValue;
        auto const actual = entry.getShareMPTID();
        expectEqualField(expected, actual, "sfShareMPTID");
    }

    {
        auto const& expected = withdrawalPolicyValue;
        auto const actual = entry.getWithdrawalPolicy();
        expectEqualField(expected, actual, "sfWithdrawalPolicy");
    }

    {
        auto const& expected = dataValue;
        auto const actualOpt = entry.getData();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfData");
        EXPECT_TRUE(entry.hasData());
    }

    {
        auto const& expected = assetsTotalValue;
        auto const actualOpt = entry.getAssetsTotal();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAssetsTotal");
        EXPECT_TRUE(entry.hasAssetsTotal());
    }

    {
        auto const& expected = assetsAvailableValue;
        auto const actualOpt = entry.getAssetsAvailable();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAssetsAvailable");
        EXPECT_TRUE(entry.hasAssetsAvailable());
    }

    {
        auto const& expected = assetsMaximumValue;
        auto const actualOpt = entry.getAssetsMaximum();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAssetsMaximum");
        EXPECT_TRUE(entry.hasAssetsMaximum());
    }

    {
        auto const& expected = lossUnrealizedValue;
        auto const actualOpt = entry.getLossUnrealized();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLossUnrealized");
        EXPECT_TRUE(entry.hasLossUnrealized());
    }

    {
        auto const& expected = yieldUnrealizedValue;
        auto const actualOpt = entry.getYieldUnrealized();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfYieldUnrealized");
        EXPECT_TRUE(entry.hasYieldUnrealized());
    }

    {
        auto const& expected = assetsDeployedValue;
        auto const actualOpt = entry.getAssetsDeployed();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAssetsDeployed");
        EXPECT_TRUE(entry.hasAssetsDeployed());
    }

    {
        auto const& expected = unearnedInterestValue;
        auto const actualOpt = entry.getUnearnedInterest();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfUnearnedInterest");
        EXPECT_TRUE(entry.hasUnearnedInterest());
    }

    {
        auto const& expected = accrualRateValue;
        auto const actualOpt = entry.getAccrualRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAccrualRate");
        EXPECT_TRUE(entry.hasAccrualRate());
    }

    {
        auto const& expected = accrualAnchorValue;
        auto const actualOpt = entry.getAccrualAnchor();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAccrualAnchor");
        EXPECT_TRUE(entry.hasAccrualAnchor());
    }

    {
        auto const& expected = accountingMethodValue;
        auto const actualOpt = entry.getAccountingMethod();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfAccountingMethod");
        EXPECT_TRUE(entry.hasAccountingMethod());
    }

    {
        auto const& expected = scaleValue;
        auto const actualOpt = entry.getScale();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfScale");
        EXPECT_TRUE(entry.hasScale());
    }

    {
        auto const& expected = lEVersionValue;
        auto const actualOpt = entry.getLEVersion();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLEVersion");
        EXPECT_TRUE(entry.hasLEVersion());
    }

    {
        auto const& expected = vaultKindValue;
        auto const actualOpt = entry.getVaultKind();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfVaultKind");
        EXPECT_TRUE(entry.hasVaultKind());
    }

    {
        auto const& expected = subscriptionDateValue;
        auto const actualOpt = entry.getSubscriptionDate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfSubscriptionDate");
        EXPECT_TRUE(entry.hasSubscriptionDate());
    }

    {
        auto const& expected = redemptionDateValue;
        auto const actualOpt = entry.getRedemptionDate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRedemptionDate");
        EXPECT_TRUE(entry.hasRedemptionDate());
    }

    {
        auto const& expected = dealingIntervalValue;
        auto const actualOpt = entry.getDealingInterval();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDealingInterval");
        EXPECT_TRUE(entry.hasDealingInterval());
    }

    {
        auto const& expected = dealingWindowValue;
        auto const actualOpt = entry.getDealingWindow();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDealingWindow");
        EXPECT_TRUE(entry.hasDealingWindow());
    }

    {
        auto const& expected = struckPriceValue;
        auto const actualOpt = entry.getStruckPrice();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfStruckPrice");
        EXPECT_TRUE(entry.hasStruckPrice());
    }

    {
        auto const& expected = struckDepositPriceValue;
        auto const actualOpt = entry.getStruckDepositPrice();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfStruckDepositPrice");
        EXPECT_TRUE(entry.hasStruckDepositPrice());
    }

    {
        auto const& expected = struckUntilValue;
        auto const actualOpt = entry.getStruckUntil();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfStruckUntil");
        EXPECT_TRUE(entry.hasStruckUntil());
    }

    {
        auto const& expected = depositFeeValue;
        auto const actualOpt = entry.getDepositFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDepositFee");
        EXPECT_TRUE(entry.hasDepositFee());
    }

    {
        auto const& expected = redemptionFeeValue;
        auto const actualOpt = entry.getRedemptionFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRedemptionFee");
        EXPECT_TRUE(entry.hasRedemptionFee());
    }

    {
        auto const& expected = redemptionPeriodValue;
        auto const actualOpt = entry.getRedemptionPeriod();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfRedemptionPeriod");
        EXPECT_TRUE(entry.hasRedemptionPeriod());
    }

    {
        auto const& expected = tranchesValue;
        auto const actualOpt = entry.getTranches();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTranches");
        EXPECT_TRUE(entry.hasTranches());
    }

    {
        auto const& expected = trancheAccrualTimeValue;
        auto const actualOpt = entry.getTrancheAccrualTime();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTrancheAccrualTime");
        EXPECT_TRUE(entry.hasTrancheAccrualTime());
    }

    {
        auto const& expected = managedPositionCountValue;
        auto const actualOpt = entry.getManagedPositionCount();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfManagedPositionCount");
        EXPECT_TRUE(entry.hasManagedPositionCount());
    }

    {
        auto const& expected = markHaltUntilValue;
        auto const actualOpt = entry.getMarkHaltUntil();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfMarkHaltUntil");
        EXPECT_TRUE(entry.hasMarkHaltUntil());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// 2 & 4) Start from an SLE, set fields directly on it, construct a builder
// from that SLE, build a new wrapper, and verify all fields (and validate()).
TEST(VaultTests, BuilderFromSleRoundTrip)
{
    UInt256 const index{2u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const sequenceValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const ownerValue = canonical_ACCOUNT();
    auto const accountValue = canonical_ACCOUNT();
    auto const dataValue = canonical_VL();
    auto const assetValue = canonical_ISSUE();
    auto const assetsTotalValue = canonical_NUMBER();
    auto const assetsAvailableValue = canonical_NUMBER();
    auto const assetsMaximumValue = canonical_NUMBER();
    auto const lossUnrealizedValue = canonical_NUMBER();
    auto const yieldUnrealizedValue = canonical_NUMBER();
    auto const assetsDeployedValue = canonical_NUMBER();
    auto const unearnedInterestValue = canonical_NUMBER();
    auto const accrualRateValue = canonical_NUMBER();
    auto const accrualAnchorValue = canonical_NUMBER();
    auto const shareMPTIDValue = canonical_UINT192();
    auto const withdrawalPolicyValue = canonical_UINT8();
    auto const accountingMethodValue = canonical_UINT8();
    auto const scaleValue = canonical_UINT8();
    auto const lEVersionValue = canonical_UINT8();
    auto const vaultKindValue = canonical_UINT8();
    auto const subscriptionDateValue = canonical_UINT32();
    auto const redemptionDateValue = canonical_UINT32();
    auto const dealingIntervalValue = canonical_UINT32();
    auto const dealingWindowValue = canonical_UINT32();
    auto const struckPriceValue = canonical_NUMBER();
    auto const struckDepositPriceValue = canonical_NUMBER();
    auto const struckUntilValue = canonical_UINT32();
    auto const depositFeeValue = canonical_UINT32();
    auto const redemptionFeeValue = canonical_UINT32();
    auto const redemptionPeriodValue = canonical_UINT32();
    auto const tranchesValue = canonical_ARRAY();
    auto const trancheAccrualTimeValue = canonical_UINT32();
    auto const managedPositionCountValue = canonical_UINT32();
    auto const markHaltUntilValue = canonical_UINT32();

    auto sle = std::make_shared<SLE>(Vault::entryType, index);

    sle->at(sfPreviousTxnID) = previousTxnIDValue;
    sle->at(sfPreviousTxnLgrSeq) = previousTxnLgrSeqValue;
    sle->at(sfSequence) = sequenceValue;
    sle->at(sfOwnerNode) = ownerNodeValue;
    sle->at(sfOwner) = ownerValue;
    sle->at(sfAccount) = accountValue;
    sle->at(sfData) = dataValue;
    sle->at(sfAsset) = STIssue(sfAsset, assetValue);
    sle->at(sfAssetsTotal) = assetsTotalValue;
    sle->at(sfAssetsAvailable) = assetsAvailableValue;
    sle->at(sfAssetsMaximum) = assetsMaximumValue;
    sle->at(sfLossUnrealized) = lossUnrealizedValue;
    sle->at(sfYieldUnrealized) = yieldUnrealizedValue;
    sle->at(sfAssetsDeployed) = assetsDeployedValue;
    sle->at(sfUnearnedInterest) = unearnedInterestValue;
    sle->at(sfAccrualRate) = accrualRateValue;
    sle->at(sfAccrualAnchor) = accrualAnchorValue;
    sle->at(sfShareMPTID) = shareMPTIDValue;
    sle->at(sfWithdrawalPolicy) = withdrawalPolicyValue;
    sle->at(sfAccountingMethod) = accountingMethodValue;
    sle->at(sfScale) = scaleValue;
    sle->at(sfLEVersion) = lEVersionValue;
    sle->at(sfVaultKind) = vaultKindValue;
    sle->at(sfSubscriptionDate) = subscriptionDateValue;
    sle->at(sfRedemptionDate) = redemptionDateValue;
    sle->at(sfDealingInterval) = dealingIntervalValue;
    sle->at(sfDealingWindow) = dealingWindowValue;
    sle->at(sfStruckPrice) = struckPriceValue;
    sle->at(sfStruckDepositPrice) = struckDepositPriceValue;
    sle->at(sfStruckUntil) = struckUntilValue;
    sle->at(sfDepositFee) = depositFeeValue;
    sle->at(sfRedemptionFee) = redemptionFeeValue;
    sle->at(sfRedemptionPeriod) = redemptionPeriodValue;
    sle->setFieldArray(sfTranches, tranchesValue);
    sle->at(sfTrancheAccrualTime) = trancheAccrualTimeValue;
    sle->at(sfManagedPositionCount) = managedPositionCountValue;
    sle->at(sfMarkHaltUntil) = markHaltUntilValue;

    VaultBuilder builderFromSle{sle};
    EXPECT_TRUE(builderFromSle.validate());

    auto const entryFromBuilder = builderFromSle.build(index);

    Vault entryFromSle{sle};
    EXPECT_TRUE(entryFromBuilder.validate());
    EXPECT_TRUE(entryFromSle.validate());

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
        auto const& expected = sequenceValue;

        auto const fromSle = entryFromSle.getSequence();
        auto const fromBuilder = entryFromBuilder.getSequence();

        expectEqualField(expected, fromSle, "sfSequence");
        expectEqualField(expected, fromBuilder, "sfSequence");
    }

    {
        auto const& expected = ownerNodeValue;

        auto const fromSle = entryFromSle.getOwnerNode();
        auto const fromBuilder = entryFromBuilder.getOwnerNode();

        expectEqualField(expected, fromSle, "sfOwnerNode");
        expectEqualField(expected, fromBuilder, "sfOwnerNode");
    }

    {
        auto const& expected = ownerValue;

        auto const fromSle = entryFromSle.getOwner();
        auto const fromBuilder = entryFromBuilder.getOwner();

        expectEqualField(expected, fromSle, "sfOwner");
        expectEqualField(expected, fromBuilder, "sfOwner");
    }

    {
        auto const& expected = accountValue;

        auto const fromSle = entryFromSle.getAccount();
        auto const fromBuilder = entryFromBuilder.getAccount();

        expectEqualField(expected, fromSle, "sfAccount");
        expectEqualField(expected, fromBuilder, "sfAccount");
    }

    {
        auto const& expected = assetValue;

        auto const fromSle = entryFromSle.getAsset();
        auto const fromBuilder = entryFromBuilder.getAsset();

        expectEqualField(expected, fromSle, "sfAsset");
        expectEqualField(expected, fromBuilder, "sfAsset");
    }

    {
        auto const& expected = shareMPTIDValue;

        auto const fromSle = entryFromSle.getShareMPTID();
        auto const fromBuilder = entryFromBuilder.getShareMPTID();

        expectEqualField(expected, fromSle, "sfShareMPTID");
        expectEqualField(expected, fromBuilder, "sfShareMPTID");
    }

    {
        auto const& expected = withdrawalPolicyValue;

        auto const fromSle = entryFromSle.getWithdrawalPolicy();
        auto const fromBuilder = entryFromBuilder.getWithdrawalPolicy();

        expectEqualField(expected, fromSle, "sfWithdrawalPolicy");
        expectEqualField(expected, fromBuilder, "sfWithdrawalPolicy");
    }

    {
        auto const& expected = dataValue;

        auto const fromSleOpt = entryFromSle.getData();
        auto const fromBuilderOpt = entryFromBuilder.getData();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfData");
        expectEqualField(expected, *fromBuilderOpt, "sfData");
    }

    {
        auto const& expected = assetsTotalValue;

        auto const fromSleOpt = entryFromSle.getAssetsTotal();
        auto const fromBuilderOpt = entryFromBuilder.getAssetsTotal();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAssetsTotal");
        expectEqualField(expected, *fromBuilderOpt, "sfAssetsTotal");
    }

    {
        auto const& expected = assetsAvailableValue;

        auto const fromSleOpt = entryFromSle.getAssetsAvailable();
        auto const fromBuilderOpt = entryFromBuilder.getAssetsAvailable();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAssetsAvailable");
        expectEqualField(expected, *fromBuilderOpt, "sfAssetsAvailable");
    }

    {
        auto const& expected = assetsMaximumValue;

        auto const fromSleOpt = entryFromSle.getAssetsMaximum();
        auto const fromBuilderOpt = entryFromBuilder.getAssetsMaximum();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAssetsMaximum");
        expectEqualField(expected, *fromBuilderOpt, "sfAssetsMaximum");
    }

    {
        auto const& expected = lossUnrealizedValue;

        auto const fromSleOpt = entryFromSle.getLossUnrealized();
        auto const fromBuilderOpt = entryFromBuilder.getLossUnrealized();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfLossUnrealized");
        expectEqualField(expected, *fromBuilderOpt, "sfLossUnrealized");
    }

    {
        auto const& expected = yieldUnrealizedValue;

        auto const fromSleOpt = entryFromSle.getYieldUnrealized();
        auto const fromBuilderOpt = entryFromBuilder.getYieldUnrealized();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfYieldUnrealized");
        expectEqualField(expected, *fromBuilderOpt, "sfYieldUnrealized");
    }

    {
        auto const& expected = assetsDeployedValue;

        auto const fromSleOpt = entryFromSle.getAssetsDeployed();
        auto const fromBuilderOpt = entryFromBuilder.getAssetsDeployed();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAssetsDeployed");
        expectEqualField(expected, *fromBuilderOpt, "sfAssetsDeployed");
    }

    {
        auto const& expected = unearnedInterestValue;

        auto const fromSleOpt = entryFromSle.getUnearnedInterest();
        auto const fromBuilderOpt = entryFromBuilder.getUnearnedInterest();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfUnearnedInterest");
        expectEqualField(expected, *fromBuilderOpt, "sfUnearnedInterest");
    }

    {
        auto const& expected = accrualRateValue;

        auto const fromSleOpt = entryFromSle.getAccrualRate();
        auto const fromBuilderOpt = entryFromBuilder.getAccrualRate();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAccrualRate");
        expectEqualField(expected, *fromBuilderOpt, "sfAccrualRate");
    }

    {
        auto const& expected = accrualAnchorValue;

        auto const fromSleOpt = entryFromSle.getAccrualAnchor();
        auto const fromBuilderOpt = entryFromBuilder.getAccrualAnchor();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAccrualAnchor");
        expectEqualField(expected, *fromBuilderOpt, "sfAccrualAnchor");
    }

    {
        auto const& expected = accountingMethodValue;

        auto const fromSleOpt = entryFromSle.getAccountingMethod();
        auto const fromBuilderOpt = entryFromBuilder.getAccountingMethod();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfAccountingMethod");
        expectEqualField(expected, *fromBuilderOpt, "sfAccountingMethod");
    }

    {
        auto const& expected = scaleValue;

        auto const fromSleOpt = entryFromSle.getScale();
        auto const fromBuilderOpt = entryFromBuilder.getScale();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfScale");
        expectEqualField(expected, *fromBuilderOpt, "sfScale");
    }

    {
        auto const& expected = lEVersionValue;

        auto const fromSleOpt = entryFromSle.getLEVersion();
        auto const fromBuilderOpt = entryFromBuilder.getLEVersion();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfLEVersion");
        expectEqualField(expected, *fromBuilderOpt, "sfLEVersion");
    }

    {
        auto const& expected = vaultKindValue;

        auto const fromSleOpt = entryFromSle.getVaultKind();
        auto const fromBuilderOpt = entryFromBuilder.getVaultKind();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfVaultKind");
        expectEqualField(expected, *fromBuilderOpt, "sfVaultKind");
    }

    {
        auto const& expected = subscriptionDateValue;

        auto const fromSleOpt = entryFromSle.getSubscriptionDate();
        auto const fromBuilderOpt = entryFromBuilder.getSubscriptionDate();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfSubscriptionDate");
        expectEqualField(expected, *fromBuilderOpt, "sfSubscriptionDate");
    }

    {
        auto const& expected = redemptionDateValue;

        auto const fromSleOpt = entryFromSle.getRedemptionDate();
        auto const fromBuilderOpt = entryFromBuilder.getRedemptionDate();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfRedemptionDate");
        expectEqualField(expected, *fromBuilderOpt, "sfRedemptionDate");
    }

    {
        auto const& expected = dealingIntervalValue;

        auto const fromSleOpt = entryFromSle.getDealingInterval();
        auto const fromBuilderOpt = entryFromBuilder.getDealingInterval();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfDealingInterval");
        expectEqualField(expected, *fromBuilderOpt, "sfDealingInterval");
    }

    {
        auto const& expected = dealingWindowValue;

        auto const fromSleOpt = entryFromSle.getDealingWindow();
        auto const fromBuilderOpt = entryFromBuilder.getDealingWindow();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfDealingWindow");
        expectEqualField(expected, *fromBuilderOpt, "sfDealingWindow");
    }

    {
        auto const& expected = struckPriceValue;

        auto const fromSleOpt = entryFromSle.getStruckPrice();
        auto const fromBuilderOpt = entryFromBuilder.getStruckPrice();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfStruckPrice");
        expectEqualField(expected, *fromBuilderOpt, "sfStruckPrice");
    }

    {
        auto const& expected = struckDepositPriceValue;

        auto const fromSleOpt = entryFromSle.getStruckDepositPrice();
        auto const fromBuilderOpt = entryFromBuilder.getStruckDepositPrice();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfStruckDepositPrice");
        expectEqualField(expected, *fromBuilderOpt, "sfStruckDepositPrice");
    }

    {
        auto const& expected = struckUntilValue;

        auto const fromSleOpt = entryFromSle.getStruckUntil();
        auto const fromBuilderOpt = entryFromBuilder.getStruckUntil();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfStruckUntil");
        expectEqualField(expected, *fromBuilderOpt, "sfStruckUntil");
    }

    {
        auto const& expected = depositFeeValue;

        auto const fromSleOpt = entryFromSle.getDepositFee();
        auto const fromBuilderOpt = entryFromBuilder.getDepositFee();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfDepositFee");
        expectEqualField(expected, *fromBuilderOpt, "sfDepositFee");
    }

    {
        auto const& expected = redemptionFeeValue;

        auto const fromSleOpt = entryFromSle.getRedemptionFee();
        auto const fromBuilderOpt = entryFromBuilder.getRedemptionFee();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfRedemptionFee");
        expectEqualField(expected, *fromBuilderOpt, "sfRedemptionFee");
    }

    {
        auto const& expected = redemptionPeriodValue;

        auto const fromSleOpt = entryFromSle.getRedemptionPeriod();
        auto const fromBuilderOpt = entryFromBuilder.getRedemptionPeriod();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfRedemptionPeriod");
        expectEqualField(expected, *fromBuilderOpt, "sfRedemptionPeriod");
    }

    {
        auto const& expected = tranchesValue;

        auto const fromSleOpt = entryFromSle.getTranches();
        auto const fromBuilderOpt = entryFromBuilder.getTranches();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfTranches");
        expectEqualField(expected, *fromBuilderOpt, "sfTranches");
    }

    {
        auto const& expected = trancheAccrualTimeValue;

        auto const fromSleOpt = entryFromSle.getTrancheAccrualTime();
        auto const fromBuilderOpt = entryFromBuilder.getTrancheAccrualTime();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfTrancheAccrualTime");
        expectEqualField(expected, *fromBuilderOpt, "sfTrancheAccrualTime");
    }

    {
        auto const& expected = managedPositionCountValue;

        auto const fromSleOpt = entryFromSle.getManagedPositionCount();
        auto const fromBuilderOpt = entryFromBuilder.getManagedPositionCount();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfManagedPositionCount");
        expectEqualField(expected, *fromBuilderOpt, "sfManagedPositionCount");
    }

    {
        auto const& expected = markHaltUntilValue;

        auto const fromSleOpt = entryFromSle.getMarkHaltUntil();
        auto const fromBuilderOpt = entryFromBuilder.getMarkHaltUntil();

        ASSERT_TRUE(fromSleOpt.has_value());
        ASSERT_TRUE(fromBuilderOpt.has_value());

        expectEqualField(expected, *fromSleOpt, "sfMarkHaltUntil");
        expectEqualField(expected, *fromBuilderOpt, "sfMarkHaltUntil");
    }

    EXPECT_EQ(entryFromSle.getKey(), index);
    EXPECT_EQ(entryFromBuilder.getKey(), index);
}

// 3) Verify wrapper throws when constructed from wrong ledger entry type.
TEST(VaultTests, WrapperThrowsOnWrongEntryType)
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

    EXPECT_THROW(Vault{wrongEntry.getSle()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong ledger entry type.
TEST(VaultTests, BuilderThrowsOnWrongEntryType)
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

    EXPECT_THROW(VaultBuilder{wrongEntry.getSle()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(VaultTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const sequenceValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const ownerValue = canonical_ACCOUNT();
    auto const accountValue = canonical_ACCOUNT();
    auto const assetValue = canonical_ISSUE();
    auto const shareMPTIDValue = canonical_UINT192();
    auto const withdrawalPolicyValue = canonical_UINT8();

    VaultBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        sequenceValue,
        ownerNodeValue,
        ownerValue,
        accountValue,
        assetValue,
        shareMPTIDValue,
        withdrawalPolicyValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasData());
    EXPECT_FALSE(entry.getData().has_value());
    EXPECT_FALSE(entry.hasAssetsTotal());
    EXPECT_FALSE(entry.getAssetsTotal().has_value());
    EXPECT_FALSE(entry.hasAssetsAvailable());
    EXPECT_FALSE(entry.getAssetsAvailable().has_value());
    EXPECT_FALSE(entry.hasAssetsMaximum());
    EXPECT_FALSE(entry.getAssetsMaximum().has_value());
    EXPECT_FALSE(entry.hasLossUnrealized());
    EXPECT_FALSE(entry.getLossUnrealized().has_value());
    EXPECT_FALSE(entry.hasYieldUnrealized());
    EXPECT_FALSE(entry.getYieldUnrealized().has_value());
    EXPECT_FALSE(entry.hasAssetsDeployed());
    EXPECT_FALSE(entry.getAssetsDeployed().has_value());
    EXPECT_FALSE(entry.hasUnearnedInterest());
    EXPECT_FALSE(entry.getUnearnedInterest().has_value());
    EXPECT_FALSE(entry.hasAccrualRate());
    EXPECT_FALSE(entry.getAccrualRate().has_value());
    EXPECT_FALSE(entry.hasAccrualAnchor());
    EXPECT_FALSE(entry.getAccrualAnchor().has_value());
    EXPECT_FALSE(entry.hasAccountingMethod());
    EXPECT_FALSE(entry.getAccountingMethod().has_value());
    EXPECT_FALSE(entry.hasScale());
    EXPECT_FALSE(entry.getScale().has_value());
    EXPECT_FALSE(entry.hasLEVersion());
    EXPECT_FALSE(entry.getLEVersion().has_value());
    EXPECT_FALSE(entry.hasVaultKind());
    EXPECT_FALSE(entry.getVaultKind().has_value());
    EXPECT_FALSE(entry.hasSubscriptionDate());
    EXPECT_FALSE(entry.getSubscriptionDate().has_value());
    EXPECT_FALSE(entry.hasRedemptionDate());
    EXPECT_FALSE(entry.getRedemptionDate().has_value());
    EXPECT_FALSE(entry.hasDealingInterval());
    EXPECT_FALSE(entry.getDealingInterval().has_value());
    EXPECT_FALSE(entry.hasDealingWindow());
    EXPECT_FALSE(entry.getDealingWindow().has_value());
    EXPECT_FALSE(entry.hasStruckPrice());
    EXPECT_FALSE(entry.getStruckPrice().has_value());
    EXPECT_FALSE(entry.hasStruckDepositPrice());
    EXPECT_FALSE(entry.getStruckDepositPrice().has_value());
    EXPECT_FALSE(entry.hasStruckUntil());
    EXPECT_FALSE(entry.getStruckUntil().has_value());
    EXPECT_FALSE(entry.hasDepositFee());
    EXPECT_FALSE(entry.getDepositFee().has_value());
    EXPECT_FALSE(entry.hasRedemptionFee());
    EXPECT_FALSE(entry.getRedemptionFee().has_value());
    EXPECT_FALSE(entry.hasRedemptionPeriod());
    EXPECT_FALSE(entry.getRedemptionPeriod().has_value());
    EXPECT_FALSE(entry.hasTranches());
    EXPECT_FALSE(entry.getTranches().has_value());
    EXPECT_FALSE(entry.hasTrancheAccrualTime());
    EXPECT_FALSE(entry.getTrancheAccrualTime().has_value());
    EXPECT_FALSE(entry.hasManagedPositionCount());
    EXPECT_FALSE(entry.getManagedPositionCount().has_value());
    EXPECT_FALSE(entry.hasMarkHaltUntil());
    EXPECT_FALSE(entry.getMarkHaltUntil().has_value());
}
}
