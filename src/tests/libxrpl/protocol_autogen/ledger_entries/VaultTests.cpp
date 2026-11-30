// Auto-generated unit tests for ledger entry Vault


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Vault.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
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
    auto const shareMPTIDValue = canonical_UINT192();
    auto const withdrawalPolicyValue = canonical_UINT8();
    auto const scaleValue = canonical_UINT8();
    auto const lEVersionValue = canonical_UINT8();
    auto const vaultKindValue = canonical_UINT8();
    auto const subscriptionDateValue = canonical_UINT32();
    auto const redemptionDateValue = canonical_UINT32();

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
    builder.setScale(scaleValue);
    builder.setLEVersion(lEVersionValue);
    builder.setVaultKind(vaultKindValue);
    builder.setSubscriptionDate(subscriptionDateValue);
    builder.setRedemptionDate(redemptionDateValue);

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

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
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
}
}
