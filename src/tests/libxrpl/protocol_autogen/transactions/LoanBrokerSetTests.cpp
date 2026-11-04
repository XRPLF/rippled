// Auto-generated unit tests for transaction LoanBrokerSet


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol_autogen/transactions/LoanBrokerSet.h>
#include <xrpl/protocol_autogen/transactions/AccountSet.h>

#include <string>

namespace xrpl::transactions {

// 1 & 4) Set fields via builder setters, build, then read them back via
// wrapper getters. After build(), validate() should succeed.
TEST(TransactionsLoanBrokerSetTests, BuilderSettersRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testLoanBrokerSet"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 1;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const vaultIDValue = canonical_UINT256();
    auto const loanBrokerIDValue = canonical_UINT256();
    auto const dataValue = canonical_VL();
    auto const managementFeeRateValue = canonical_UINT16();
    auto const debtMaximumValue = canonical_NUMBER();
    auto const coverRateMinimumValue = canonical_UINT32();
    auto const coverRateLiquidationValue = canonical_UINT32();
    auto const domainIDValue = canonical_UINT256();
    auto const collateralAssetValue = canonical_ISSUE();
    auto const priceOraclesValue = canonical_ARRAY();
    auto const priceMaxAgeValue = canonical_UINT32();
    auto const lTVInitialValue = canonical_UINT32();
    auto const lTVMaintenanceValue = canonical_UINT32();
    auto const lTVLiquidationValue = canonical_UINT32();
    auto const marginCallPeriodValue = canonical_UINT32();
    auto const liquidationBonusValue = canonical_UINT32();

    LoanBrokerSetBuilder builder{
        accountValue,
        vaultIDValue,
        sequenceValue,
        feeValue
    };

    // Set optional fields
    builder.setLoanBrokerID(loanBrokerIDValue);
    builder.setData(dataValue);
    builder.setManagementFeeRate(managementFeeRateValue);
    builder.setDebtMaximum(debtMaximumValue);
    builder.setCoverRateMinimum(coverRateMinimumValue);
    builder.setCoverRateLiquidation(coverRateLiquidationValue);
    builder.setDomainID(domainIDValue);
    builder.setCollateralAsset(collateralAssetValue);
    builder.setPriceOracles(priceOraclesValue);
    builder.setPriceMaxAge(priceMaxAgeValue);
    builder.setLTVInitial(lTVInitialValue);
    builder.setLTVMaintenance(lTVMaintenanceValue);
    builder.setLTVLiquidation(lTVLiquidationValue);
    builder.setMarginCallPeriod(marginCallPeriodValue);
    builder.setLiquidationBonus(liquidationBonusValue);

    auto tx = builder.build(publicKey, secretKey);

    std::string reason;
    EXPECT_TRUE(tx.validate(reason)) << reason;

    // Verify signing was applied
    EXPECT_FALSE(tx.getSigningPubKey().empty());
    EXPECT_TRUE(tx.hasTxnSignature());

    // Verify common fields
    EXPECT_EQ(tx.getAccount(), accountValue);
    EXPECT_EQ(tx.getSequence(), sequenceValue);
    EXPECT_EQ(tx.getFee(), feeValue);

    // Verify required fields
    {
        auto const& expected = vaultIDValue;
        auto const actual = tx.getVaultID();
        expectEqualField(expected, actual, "sfVaultID");
    }

    // Verify optional fields
    {
        auto const& expected = loanBrokerIDValue;
        auto const actualOpt = tx.getLoanBrokerID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLoanBrokerID should be present";
        expectEqualField(expected, *actualOpt, "sfLoanBrokerID");
        EXPECT_TRUE(tx.hasLoanBrokerID());
    }

    {
        auto const& expected = dataValue;
        auto const actualOpt = tx.getData();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfData should be present";
        expectEqualField(expected, *actualOpt, "sfData");
        EXPECT_TRUE(tx.hasData());
    }

    {
        auto const& expected = managementFeeRateValue;
        auto const actualOpt = tx.getManagementFeeRate();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfManagementFeeRate should be present";
        expectEqualField(expected, *actualOpt, "sfManagementFeeRate");
        EXPECT_TRUE(tx.hasManagementFeeRate());
    }

    {
        auto const& expected = debtMaximumValue;
        auto const actualOpt = tx.getDebtMaximum();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfDebtMaximum should be present";
        expectEqualField(expected, *actualOpt, "sfDebtMaximum");
        EXPECT_TRUE(tx.hasDebtMaximum());
    }

    {
        auto const& expected = coverRateMinimumValue;
        auto const actualOpt = tx.getCoverRateMinimum();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCoverRateMinimum should be present";
        expectEqualField(expected, *actualOpt, "sfCoverRateMinimum");
        EXPECT_TRUE(tx.hasCoverRateMinimum());
    }

    {
        auto const& expected = coverRateLiquidationValue;
        auto const actualOpt = tx.getCoverRateLiquidation();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCoverRateLiquidation should be present";
        expectEqualField(expected, *actualOpt, "sfCoverRateLiquidation");
        EXPECT_TRUE(tx.hasCoverRateLiquidation());
    }

    {
        auto const& expected = domainIDValue;
        auto const actualOpt = tx.getDomainID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfDomainID should be present";
        expectEqualField(expected, *actualOpt, "sfDomainID");
        EXPECT_TRUE(tx.hasDomainID());
    }

    {
        auto const& expected = collateralAssetValue;
        auto const actualOpt = tx.getCollateralAsset();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCollateralAsset should be present";
        expectEqualField(expected, *actualOpt, "sfCollateralAsset");
        EXPECT_TRUE(tx.hasCollateralAsset());
    }

    {
        auto const& expected = priceOraclesValue;
        auto const actualOpt = tx.getPriceOracles();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPriceOracles should be present";
        expectEqualField(expected, *actualOpt, "sfPriceOracles");
        EXPECT_TRUE(tx.hasPriceOracles());
    }

    {
        auto const& expected = priceMaxAgeValue;
        auto const actualOpt = tx.getPriceMaxAge();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPriceMaxAge should be present";
        expectEqualField(expected, *actualOpt, "sfPriceMaxAge");
        EXPECT_TRUE(tx.hasPriceMaxAge());
    }

    {
        auto const& expected = lTVInitialValue;
        auto const actualOpt = tx.getLTVInitial();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVInitial should be present";
        expectEqualField(expected, *actualOpt, "sfLTVInitial");
        EXPECT_TRUE(tx.hasLTVInitial());
    }

    {
        auto const& expected = lTVMaintenanceValue;
        auto const actualOpt = tx.getLTVMaintenance();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVMaintenance should be present";
        expectEqualField(expected, *actualOpt, "sfLTVMaintenance");
        EXPECT_TRUE(tx.hasLTVMaintenance());
    }

    {
        auto const& expected = lTVLiquidationValue;
        auto const actualOpt = tx.getLTVLiquidation();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVLiquidation should be present";
        expectEqualField(expected, *actualOpt, "sfLTVLiquidation");
        EXPECT_TRUE(tx.hasLTVLiquidation());
    }

    {
        auto const& expected = marginCallPeriodValue;
        auto const actualOpt = tx.getMarginCallPeriod();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfMarginCallPeriod should be present";
        expectEqualField(expected, *actualOpt, "sfMarginCallPeriod");
        EXPECT_TRUE(tx.hasMarginCallPeriod());
    }

    {
        auto const& expected = liquidationBonusValue;
        auto const actualOpt = tx.getLiquidationBonus();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLiquidationBonus should be present";
        expectEqualField(expected, *actualOpt, "sfLiquidationBonus");
        EXPECT_TRUE(tx.hasLiquidationBonus());
    }

}

// 2 & 4) Start from an STTx, construct a builder from it, build a new wrapper,
// and verify all fields match.
TEST(TransactionsLoanBrokerSetTests, BuilderFromStTxRoundTrip)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testLoanBrokerSetFromTx"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 2;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific field values
    auto const vaultIDValue = canonical_UINT256();
    auto const loanBrokerIDValue = canonical_UINT256();
    auto const dataValue = canonical_VL();
    auto const managementFeeRateValue = canonical_UINT16();
    auto const debtMaximumValue = canonical_NUMBER();
    auto const coverRateMinimumValue = canonical_UINT32();
    auto const coverRateLiquidationValue = canonical_UINT32();
    auto const domainIDValue = canonical_UINT256();
    auto const collateralAssetValue = canonical_ISSUE();
    auto const priceOraclesValue = canonical_ARRAY();
    auto const priceMaxAgeValue = canonical_UINT32();
    auto const lTVInitialValue = canonical_UINT32();
    auto const lTVMaintenanceValue = canonical_UINT32();
    auto const lTVLiquidationValue = canonical_UINT32();
    auto const marginCallPeriodValue = canonical_UINT32();
    auto const liquidationBonusValue = canonical_UINT32();

    // Build an initial transaction
    LoanBrokerSetBuilder initialBuilder{
        accountValue,
        vaultIDValue,
        sequenceValue,
        feeValue
    };

    initialBuilder.setLoanBrokerID(loanBrokerIDValue);
    initialBuilder.setData(dataValue);
    initialBuilder.setManagementFeeRate(managementFeeRateValue);
    initialBuilder.setDebtMaximum(debtMaximumValue);
    initialBuilder.setCoverRateMinimum(coverRateMinimumValue);
    initialBuilder.setCoverRateLiquidation(coverRateLiquidationValue);
    initialBuilder.setDomainID(domainIDValue);
    initialBuilder.setCollateralAsset(collateralAssetValue);
    initialBuilder.setPriceOracles(priceOraclesValue);
    initialBuilder.setPriceMaxAge(priceMaxAgeValue);
    initialBuilder.setLTVInitial(lTVInitialValue);
    initialBuilder.setLTVMaintenance(lTVMaintenanceValue);
    initialBuilder.setLTVLiquidation(lTVLiquidationValue);
    initialBuilder.setMarginCallPeriod(marginCallPeriodValue);
    initialBuilder.setLiquidationBonus(liquidationBonusValue);

    auto initialTx = initialBuilder.build(publicKey, secretKey);

    // Create builder from existing STTx
    LoanBrokerSetBuilder builderFromTx{initialTx.getSTTx()};

    auto rebuiltTx = builderFromTx.build(publicKey, secretKey);

    std::string reason;
    EXPECT_TRUE(rebuiltTx.validate(reason)) << reason;

    // Verify common fields
    EXPECT_EQ(rebuiltTx.getAccount(), accountValue);
    EXPECT_EQ(rebuiltTx.getSequence(), sequenceValue);
    EXPECT_EQ(rebuiltTx.getFee(), feeValue);

    // Verify required fields
    {
        auto const& expected = vaultIDValue;
        auto const actual = rebuiltTx.getVaultID();
        expectEqualField(expected, actual, "sfVaultID");
    }

    // Verify optional fields
    {
        auto const& expected = loanBrokerIDValue;
        auto const actualOpt = rebuiltTx.getLoanBrokerID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLoanBrokerID should be present";
        expectEqualField(expected, *actualOpt, "sfLoanBrokerID");
    }

    {
        auto const& expected = dataValue;
        auto const actualOpt = rebuiltTx.getData();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfData should be present";
        expectEqualField(expected, *actualOpt, "sfData");
    }

    {
        auto const& expected = managementFeeRateValue;
        auto const actualOpt = rebuiltTx.getManagementFeeRate();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfManagementFeeRate should be present";
        expectEqualField(expected, *actualOpt, "sfManagementFeeRate");
    }

    {
        auto const& expected = debtMaximumValue;
        auto const actualOpt = rebuiltTx.getDebtMaximum();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfDebtMaximum should be present";
        expectEqualField(expected, *actualOpt, "sfDebtMaximum");
    }

    {
        auto const& expected = coverRateMinimumValue;
        auto const actualOpt = rebuiltTx.getCoverRateMinimum();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCoverRateMinimum should be present";
        expectEqualField(expected, *actualOpt, "sfCoverRateMinimum");
    }

    {
        auto const& expected = coverRateLiquidationValue;
        auto const actualOpt = rebuiltTx.getCoverRateLiquidation();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCoverRateLiquidation should be present";
        expectEqualField(expected, *actualOpt, "sfCoverRateLiquidation");
    }

    {
        auto const& expected = domainIDValue;
        auto const actualOpt = rebuiltTx.getDomainID();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfDomainID should be present";
        expectEqualField(expected, *actualOpt, "sfDomainID");
    }

    {
        auto const& expected = collateralAssetValue;
        auto const actualOpt = rebuiltTx.getCollateralAsset();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfCollateralAsset should be present";
        expectEqualField(expected, *actualOpt, "sfCollateralAsset");
    }

    {
        auto const& expected = priceOraclesValue;
        auto const actualOpt = rebuiltTx.getPriceOracles();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPriceOracles should be present";
        expectEqualField(expected, *actualOpt, "sfPriceOracles");
    }

    {
        auto const& expected = priceMaxAgeValue;
        auto const actualOpt = rebuiltTx.getPriceMaxAge();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfPriceMaxAge should be present";
        expectEqualField(expected, *actualOpt, "sfPriceMaxAge");
    }

    {
        auto const& expected = lTVInitialValue;
        auto const actualOpt = rebuiltTx.getLTVInitial();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVInitial should be present";
        expectEqualField(expected, *actualOpt, "sfLTVInitial");
    }

    {
        auto const& expected = lTVMaintenanceValue;
        auto const actualOpt = rebuiltTx.getLTVMaintenance();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVMaintenance should be present";
        expectEqualField(expected, *actualOpt, "sfLTVMaintenance");
    }

    {
        auto const& expected = lTVLiquidationValue;
        auto const actualOpt = rebuiltTx.getLTVLiquidation();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLTVLiquidation should be present";
        expectEqualField(expected, *actualOpt, "sfLTVLiquidation");
    }

    {
        auto const& expected = marginCallPeriodValue;
        auto const actualOpt = rebuiltTx.getMarginCallPeriod();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfMarginCallPeriod should be present";
        expectEqualField(expected, *actualOpt, "sfMarginCallPeriod");
    }

    {
        auto const& expected = liquidationBonusValue;
        auto const actualOpt = rebuiltTx.getLiquidationBonus();
        ASSERT_TRUE(actualOpt.has_value()) << "Optional field sfLiquidationBonus should be present";
        expectEqualField(expected, *actualOpt, "sfLiquidationBonus");
    }

}

// 3) Verify wrapper throws when constructed from wrong transaction type.
TEST(TransactionsLoanBrokerSetTests, WrapperThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongType"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(LoanBrokerSet{wrongTx.getSTTx()}, std::runtime_error);
}

// 4) Verify builder throws when constructed from wrong transaction type.
TEST(TransactionsLoanBrokerSetTests, BuilderThrowsOnWrongTxType)
{
    // Build a valid transaction of a different type
    auto const [pk, sk] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testWrongTypeBuilder"));
    auto const account = calcAccountID(pk);

    AccountSetBuilder wrongBuilder{account, 1, canonical_AMOUNT()};
    auto wrongTx = wrongBuilder.build(pk, sk);

    EXPECT_THROW(LoanBrokerSetBuilder{wrongTx.getSTTx()}, std::runtime_error);
}

// 5) Build with only required fields and verify optional fields return nullopt.
TEST(TransactionsLoanBrokerSetTests, OptionalFieldsReturnNullopt)
{
    // Generate a deterministic keypair for signing
    auto const [publicKey, secretKey] =
        generateKeyPair(KeyType::Secp256k1, generateSeed("testLoanBrokerSetNullopt"));

    // Common transaction fields
    auto const accountValue = calcAccountID(publicKey);
    std::uint32_t const sequenceValue = 3;
    auto const feeValue = canonical_AMOUNT();

    // Transaction-specific required field values
    auto const vaultIDValue = canonical_UINT256();

    LoanBrokerSetBuilder builder{
        accountValue,
        vaultIDValue,
        sequenceValue,
        feeValue
    };

    // Do NOT set optional fields

    auto tx = builder.build(publicKey, secretKey);

    // Verify optional fields are not present
    EXPECT_FALSE(tx.hasLoanBrokerID());
    EXPECT_FALSE(tx.getLoanBrokerID().has_value());
    EXPECT_FALSE(tx.hasData());
    EXPECT_FALSE(tx.getData().has_value());
    EXPECT_FALSE(tx.hasManagementFeeRate());
    EXPECT_FALSE(tx.getManagementFeeRate().has_value());
    EXPECT_FALSE(tx.hasDebtMaximum());
    EXPECT_FALSE(tx.getDebtMaximum().has_value());
    EXPECT_FALSE(tx.hasCoverRateMinimum());
    EXPECT_FALSE(tx.getCoverRateMinimum().has_value());
    EXPECT_FALSE(tx.hasCoverRateLiquidation());
    EXPECT_FALSE(tx.getCoverRateLiquidation().has_value());
    EXPECT_FALSE(tx.hasDomainID());
    EXPECT_FALSE(tx.getDomainID().has_value());
    EXPECT_FALSE(tx.hasCollateralAsset());
    EXPECT_FALSE(tx.getCollateralAsset().has_value());
    EXPECT_FALSE(tx.hasPriceOracles());
    EXPECT_FALSE(tx.getPriceOracles().has_value());
    EXPECT_FALSE(tx.hasPriceMaxAge());
    EXPECT_FALSE(tx.getPriceMaxAge().has_value());
    EXPECT_FALSE(tx.hasLTVInitial());
    EXPECT_FALSE(tx.getLTVInitial().has_value());
    EXPECT_FALSE(tx.hasLTVMaintenance());
    EXPECT_FALSE(tx.getLTVMaintenance().has_value());
    EXPECT_FALSE(tx.hasLTVLiquidation());
    EXPECT_FALSE(tx.getLTVLiquidation().has_value());
    EXPECT_FALSE(tx.hasMarginCallPeriod());
    EXPECT_FALSE(tx.getMarginCallPeriod().has_value());
    EXPECT_FALSE(tx.hasLiquidationBonus());
    EXPECT_FALSE(tx.getLiquidationBonus().has_value());
}

}
