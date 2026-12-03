#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <gtest/gtest.h>
#include <helpers/TxTest.h>

#include <cstdint>
#include <memory>

namespace xrpl {
namespace {

// A bare Loan with only the two fields that isPaymentLate reads, not a valid ledger entry.
std::shared_ptr<SLE>
makeLoan(std::uint32_t paymentRemaining, std::uint32_t nextPaymentDueDate)
{
    auto loan = std::make_shared<SLE>(keylet::loan(uint256(1)));
    loan->at(sfPaymentRemaining) = paymentRemaining;
    loan->at(sfNextPaymentDueDate) = nextPaymentDueDate;
    return loan;
}

}  // namespace

// A paid-off loan has no payment left and a due date of 0, which is before any close time.
TEST(LendingHelpers, paid_off_loan_is_not_late)
{
    test::TxTest env;
    env.close();
    auto const loan = makeLoan(0, 0);

    bool const late = isPaymentLate(env.getOpenLedger(), loan);

    EXPECT_FALSE(late);
}

// The same due date is late as soon as the loan has a payment left.
TEST(LendingHelpers, loan_with_a_payment_left_is_late_past_its_due_date)
{
    test::TxTest env;
    env.close();
    auto const loan = makeLoan(1, 0);

    bool const late = isPaymentLate(env.getOpenLedger(), loan);

    EXPECT_TRUE(late);
}

}  // namespace xrpl
