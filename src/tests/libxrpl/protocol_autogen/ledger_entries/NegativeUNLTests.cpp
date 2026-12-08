// Auto-generated unit tests for ledger entry NegativeUNL


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/NegativeUNL.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(NegativeUNLTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const disabledValidatorsValue = canonical_ARRAY();
    auto const validatorToDisableValue = canonical_VL();
    auto const validatorToReEnableValue = canonical_VL();
    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();

    NegativeUNLBuilder builder{
    };

    builder.setDisabledValidators(disabledValidatorsValue);
    builder.setValidatorToDisable(validatorToDisableValue);
    builder.setValidatorToReEnable(validatorToReEnableValue);
    builder.setPreviousTxnID(previousTxnIDValue);
    builder.setPreviousTxnLgrSeq(previousTxnLgrSeqValue);

    builder.setLedgerIndex(index);
    builder.setFlags(0x1u);

    EXPECT_TRUE(builder.validate());

    auto const entry = builder.build(index);

    EXPECT_TRUE(entry.validate());

    {
        auto const& expected = disabledValidatorsValue;
        auto const actualOpt = entry.getDisabledValidators();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfDisabledValidators");
        EXPECT_TRUE(entry.hasDisabledValidators());
    }

    {
        auto const& expected = validatorToDisableValue;
        auto const actualOpt = entry.getValidatorToDisable();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfValidatorToDisable");
        EXPECT_TRUE(entry.hasValidatorToDisable());
    }

    {
        auto const& expected = validatorToReEnableValue;
        auto const actualOpt = entry.getValidatorToReEnable();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfValidatorToReEnable");
        EXPECT_TRUE(entry.hasValidatorToReEnable());
    }

    {
        auto const& expected = previousTxnIDValue;
        auto const actualOpt = entry.getPreviousTxnID();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnID");
        EXPECT_TRUE(entry.hasPreviousTxnID());
    }

    {
        auto const& expected = previousTxnLgrSeqValue;
        auto const actualOpt = entry.getPreviousTxnLgrSeq();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousTxnLgrSeq");
        EXPECT_TRUE(entry.hasPreviousTxnLgrSeq());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(NegativeUNLTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};


    NegativeUNLBuilder builder{
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasDisabledValidators());
    EXPECT_FALSE(entry.getDisabledValidators().has_value());
    EXPECT_FALSE(entry.hasValidatorToDisable());
    EXPECT_FALSE(entry.getValidatorToDisable().has_value());
    EXPECT_FALSE(entry.hasValidatorToReEnable());
    EXPECT_FALSE(entry.getValidatorToReEnable().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnID());
    EXPECT_FALSE(entry.getPreviousTxnID().has_value());
    EXPECT_FALSE(entry.hasPreviousTxnLgrSeq());
    EXPECT_FALSE(entry.getPreviousTxnLgrSeq().has_value());
}
}
