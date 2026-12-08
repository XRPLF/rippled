// Auto-generated unit tests for ledger entry Loan


#include <gtest/gtest.h>

#include <protocol_autogen/TestHelpers.h>

#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol_autogen/ledger_entries/Loan.h>

#include <string>

namespace xrpl::ledger_entries {

// Set fields via builder setters, build, then read them back via wrapper
// getters. After build(), validate() should succeed for both the builder's
// STObject and the wrapper's SLE.
TEST(LoanTests, BuilderSettersRoundTrip)
{
    UInt256 const index{1u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const loanBrokerNodeValue = canonical_UINT64();
    auto const loanBrokerIDValue = canonical_UINT256();
    auto const loanSequenceValue = canonical_UINT32();
    auto const borrowerValue = canonical_ACCOUNT();
    auto const loanOriginationFeeValue = canonical_NUMBER();
    auto const loanServiceFeeValue = canonical_NUMBER();
    auto const latePaymentFeeValue = canonical_NUMBER();
    auto const closePaymentFeeValue = canonical_NUMBER();
    auto const overpaymentFeeValue = canonical_UINT32();
    auto const interestRateValue = canonical_UINT32();
    auto const lateInterestRateValue = canonical_UINT32();
    auto const closeInterestRateValue = canonical_UINT32();
    auto const overpaymentInterestRateValue = canonical_UINT32();
    auto const startDateValue = canonical_UINT32();
    auto const paymentIntervalValue = canonical_UINT32();
    auto const gracePeriodValue = canonical_UINT32();
    auto const previousPaymentDueDateValue = canonical_UINT32();
    auto const nextPaymentDueDateValue = canonical_UINT32();
    auto const paymentRemainingValue = canonical_UINT32();
    auto const periodicPaymentValue = canonical_NUMBER();
    auto const principalOutstandingValue = canonical_NUMBER();
    auto const totalValueOutstandingValue = canonical_NUMBER();
    auto const managementFeeOutstandingValue = canonical_NUMBER();
    auto const loanScaleValue = canonical_INT32();

    LoanBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        ownerNodeValue,
        loanBrokerNodeValue,
        loanBrokerIDValue,
        loanSequenceValue,
        borrowerValue,
        startDateValue,
        paymentIntervalValue,
        periodicPaymentValue
    };

    builder.setLoanOriginationFee(loanOriginationFeeValue);
    builder.setLoanServiceFee(loanServiceFeeValue);
    builder.setLatePaymentFee(latePaymentFeeValue);
    builder.setClosePaymentFee(closePaymentFeeValue);
    builder.setOverpaymentFee(overpaymentFeeValue);
    builder.setInterestRate(interestRateValue);
    builder.setLateInterestRate(lateInterestRateValue);
    builder.setCloseInterestRate(closeInterestRateValue);
    builder.setOverpaymentInterestRate(overpaymentInterestRateValue);
    builder.setGracePeriod(gracePeriodValue);
    builder.setPreviousPaymentDueDate(previousPaymentDueDateValue);
    builder.setNextPaymentDueDate(nextPaymentDueDateValue);
    builder.setPaymentRemaining(paymentRemainingValue);
    builder.setPrincipalOutstanding(principalOutstandingValue);
    builder.setTotalValueOutstanding(totalValueOutstandingValue);
    builder.setManagementFeeOutstanding(managementFeeOutstandingValue);
    builder.setLoanScale(loanScaleValue);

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
        auto const& expected = ownerNodeValue;
        auto const actual = entry.getOwnerNode();
        expectEqualField(expected, actual, "sfOwnerNode");
    }

    {
        auto const& expected = loanBrokerNodeValue;
        auto const actual = entry.getLoanBrokerNode();
        expectEqualField(expected, actual, "sfLoanBrokerNode");
    }

    {
        auto const& expected = loanBrokerIDValue;
        auto const actual = entry.getLoanBrokerID();
        expectEqualField(expected, actual, "sfLoanBrokerID");
    }

    {
        auto const& expected = loanSequenceValue;
        auto const actual = entry.getLoanSequence();
        expectEqualField(expected, actual, "sfLoanSequence");
    }

    {
        auto const& expected = borrowerValue;
        auto const actual = entry.getBorrower();
        expectEqualField(expected, actual, "sfBorrower");
    }

    {
        auto const& expected = startDateValue;
        auto const actual = entry.getStartDate();
        expectEqualField(expected, actual, "sfStartDate");
    }

    {
        auto const& expected = paymentIntervalValue;
        auto const actual = entry.getPaymentInterval();
        expectEqualField(expected, actual, "sfPaymentInterval");
    }

    {
        auto const& expected = periodicPaymentValue;
        auto const actual = entry.getPeriodicPayment();
        expectEqualField(expected, actual, "sfPeriodicPayment");
    }

    {
        auto const& expected = loanOriginationFeeValue;
        auto const actualOpt = entry.getLoanOriginationFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLoanOriginationFee");
        EXPECT_TRUE(entry.hasLoanOriginationFee());
    }

    {
        auto const& expected = loanServiceFeeValue;
        auto const actualOpt = entry.getLoanServiceFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLoanServiceFee");
        EXPECT_TRUE(entry.hasLoanServiceFee());
    }

    {
        auto const& expected = latePaymentFeeValue;
        auto const actualOpt = entry.getLatePaymentFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLatePaymentFee");
        EXPECT_TRUE(entry.hasLatePaymentFee());
    }

    {
        auto const& expected = closePaymentFeeValue;
        auto const actualOpt = entry.getClosePaymentFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfClosePaymentFee");
        EXPECT_TRUE(entry.hasClosePaymentFee());
    }

    {
        auto const& expected = overpaymentFeeValue;
        auto const actualOpt = entry.getOverpaymentFee();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfOverpaymentFee");
        EXPECT_TRUE(entry.hasOverpaymentFee());
    }

    {
        auto const& expected = interestRateValue;
        auto const actualOpt = entry.getInterestRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfInterestRate");
        EXPECT_TRUE(entry.hasInterestRate());
    }

    {
        auto const& expected = lateInterestRateValue;
        auto const actualOpt = entry.getLateInterestRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLateInterestRate");
        EXPECT_TRUE(entry.hasLateInterestRate());
    }

    {
        auto const& expected = closeInterestRateValue;
        auto const actualOpt = entry.getCloseInterestRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfCloseInterestRate");
        EXPECT_TRUE(entry.hasCloseInterestRate());
    }

    {
        auto const& expected = overpaymentInterestRateValue;
        auto const actualOpt = entry.getOverpaymentInterestRate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfOverpaymentInterestRate");
        EXPECT_TRUE(entry.hasOverpaymentInterestRate());
    }

    {
        auto const& expected = gracePeriodValue;
        auto const actualOpt = entry.getGracePeriod();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfGracePeriod");
        EXPECT_TRUE(entry.hasGracePeriod());
    }

    {
        auto const& expected = previousPaymentDueDateValue;
        auto const actualOpt = entry.getPreviousPaymentDueDate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPreviousPaymentDueDate");
        EXPECT_TRUE(entry.hasPreviousPaymentDueDate());
    }

    {
        auto const& expected = nextPaymentDueDateValue;
        auto const actualOpt = entry.getNextPaymentDueDate();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfNextPaymentDueDate");
        EXPECT_TRUE(entry.hasNextPaymentDueDate());
    }

    {
        auto const& expected = paymentRemainingValue;
        auto const actualOpt = entry.getPaymentRemaining();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPaymentRemaining");
        EXPECT_TRUE(entry.hasPaymentRemaining());
    }

    {
        auto const& expected = principalOutstandingValue;
        auto const actualOpt = entry.getPrincipalOutstanding();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfPrincipalOutstanding");
        EXPECT_TRUE(entry.hasPrincipalOutstanding());
    }

    {
        auto const& expected = totalValueOutstandingValue;
        auto const actualOpt = entry.getTotalValueOutstanding();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfTotalValueOutstanding");
        EXPECT_TRUE(entry.hasTotalValueOutstanding());
    }

    {
        auto const& expected = managementFeeOutstandingValue;
        auto const actualOpt = entry.getManagementFeeOutstanding();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfManagementFeeOutstanding");
        EXPECT_TRUE(entry.hasManagementFeeOutstanding());
    }

    {
        auto const& expected = loanScaleValue;
        auto const actualOpt = entry.getLoanScale();
        ASSERT_TRUE(actualOpt.has_value());
        expectEqualField(expected, *actualOpt, "sfLoanScale");
        EXPECT_TRUE(entry.hasLoanScale());
    }

    EXPECT_TRUE(entry.hasLedgerIndex());
    auto const ledgerIndex = entry.getLedgerIndex();
    ASSERT_TRUE(ledgerIndex.has_value());
    EXPECT_EQ(*ledgerIndex, index);
    EXPECT_EQ(entry.getKey(), index);
}

// Build with only required fields and verify optional fields return nullopt.
TEST(LoanTests, OptionalFieldsReturnNullopt)
{
    UInt256 const index{3u};

    auto const previousTxnIDValue = canonical_UINT256();
    auto const previousTxnLgrSeqValue = canonical_UINT32();
    auto const ownerNodeValue = canonical_UINT64();
    auto const loanBrokerNodeValue = canonical_UINT64();
    auto const loanBrokerIDValue = canonical_UINT256();
    auto const loanSequenceValue = canonical_UINT32();
    auto const borrowerValue = canonical_ACCOUNT();
    auto const startDateValue = canonical_UINT32();
    auto const paymentIntervalValue = canonical_UINT32();
    auto const periodicPaymentValue = canonical_NUMBER();

    LoanBuilder builder{
        previousTxnIDValue,
        previousTxnLgrSeqValue,
        ownerNodeValue,
        loanBrokerNodeValue,
        loanBrokerIDValue,
        loanSequenceValue,
        borrowerValue,
        startDateValue,
        paymentIntervalValue,
        periodicPaymentValue
    };

    auto const entry = builder.build(index);

    // Verify optional fields are not present
    EXPECT_FALSE(entry.hasLoanOriginationFee());
    EXPECT_FALSE(entry.getLoanOriginationFee().has_value());
    EXPECT_FALSE(entry.hasLoanServiceFee());
    EXPECT_FALSE(entry.getLoanServiceFee().has_value());
    EXPECT_FALSE(entry.hasLatePaymentFee());
    EXPECT_FALSE(entry.getLatePaymentFee().has_value());
    EXPECT_FALSE(entry.hasClosePaymentFee());
    EXPECT_FALSE(entry.getClosePaymentFee().has_value());
    EXPECT_FALSE(entry.hasOverpaymentFee());
    EXPECT_FALSE(entry.getOverpaymentFee().has_value());
    EXPECT_FALSE(entry.hasInterestRate());
    EXPECT_FALSE(entry.getInterestRate().has_value());
    EXPECT_FALSE(entry.hasLateInterestRate());
    EXPECT_FALSE(entry.getLateInterestRate().has_value());
    EXPECT_FALSE(entry.hasCloseInterestRate());
    EXPECT_FALSE(entry.getCloseInterestRate().has_value());
    EXPECT_FALSE(entry.hasOverpaymentInterestRate());
    EXPECT_FALSE(entry.getOverpaymentInterestRate().has_value());
    EXPECT_FALSE(entry.hasGracePeriod());
    EXPECT_FALSE(entry.getGracePeriod().has_value());
    EXPECT_FALSE(entry.hasPreviousPaymentDueDate());
    EXPECT_FALSE(entry.getPreviousPaymentDueDate().has_value());
    EXPECT_FALSE(entry.hasNextPaymentDueDate());
    EXPECT_FALSE(entry.getNextPaymentDueDate().has_value());
    EXPECT_FALSE(entry.hasPaymentRemaining());
    EXPECT_FALSE(entry.getPaymentRemaining().has_value());
    EXPECT_FALSE(entry.hasPrincipalOutstanding());
    EXPECT_FALSE(entry.getPrincipalOutstanding().has_value());
    EXPECT_FALSE(entry.hasTotalValueOutstanding());
    EXPECT_FALSE(entry.getTotalValueOutstanding().has_value());
    EXPECT_FALSE(entry.hasManagementFeeOutstanding());
    EXPECT_FALSE(entry.getManagementFeeOutstanding().has_value());
    EXPECT_FALSE(entry.hasLoanScale());
    EXPECT_FALSE(entry.getLoanScale().has_value());
}
}
