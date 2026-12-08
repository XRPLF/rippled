#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/Units.h>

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

constexpr std::uint32_t kDay = 24 * 60 * 60;
constexpr std::uint32_t kMonth = 30 * kDay;
// 12% a year.
constexpr TenthBips32 kLateRate{12'000};

NetClock::time_point
at(std::uint32_t seconds)
{
    return NetClock::time_point{NetClock::duration{seconds}};
}

// Late interest charged once per overdue second: principal outstanding for at most one interval,
// principal repaid for every overdue second.
Number
lateInterest(
    Number const& principal,
    Number const& repaid,
    std::uint32_t now,
    std::uint32_t dueDate,
    std::uint32_t interval)
{
    return detail::loanLatePaymentInterest(
        principal, repaid, kLateRate, at(now), dueDate, interval);
}

// Late interest on the whole principal for every overdue second, as charged before
// fixLendingProtocolV1_2.
Number
wholePrincipalLateInterest(Number const& principal, std::uint32_t now, std::uint32_t dueDate)
{
    return detail::loanLatePaymentInterest(principal, kLateRate, at(now), dueDate);
}

// |a - b| <= tolerance.
bool
withinTolerance(Number const& a, Number const& b, Number const& tolerance)
{
    Number const difference = a - b;
    return (difference < beast::kZero ? -difference : difference) <= tolerance;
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

// A payment on or before its due date pays no late interest.
TEST(LendingHelpers, late_interest_is_zero_until_the_due_date_passes)
{
    std::uint32_t const dueDate = 1'000'000;

    EXPECT_EQ(lateInterest(Number{1'200}, Number{100}, dueDate, dueDate, kMonth), Number{0});
    EXPECT_EQ(lateInterest(Number{1'200}, Number{100}, dueDate - 1, dueDate, kMonth), Number{0});
}

// No principal or no LateInterestRate pays no late interest.
TEST(LendingHelpers, late_interest_is_zero_without_principal_or_rate)
{
    std::uint32_t const dueDate = 1'000'000;
    std::uint32_t const now = dueDate + (3 * kMonth);

    EXPECT_EQ(lateInterest(Number{0}, Number{0}, now, dueDate, kMonth), Number{0});
    EXPECT_EQ(
        detail::loanLatePaymentInterest(
            Number{1'200}, Number{100}, TenthBips32{0}, at(now), dueDate, kMonth),
        Number{0});
}

// Less than one interval late, the whole principal is charged for every overdue second, exactly
// as before.
TEST(LendingHelpers, late_interest_within_one_interval_is_unchanged)
{
    std::uint32_t const dueDate = 1'000'000;

    for (std::uint32_t const late : {1U, kDay, kMonth - 1, kMonth})
    {
        EXPECT_EQ(
            lateInterest(Number{1'200}, Number{100}, dueDate + late, dueDate, kMonth),
            wholePrincipalLateInterest(Number{1'200}, dueDate + late, dueDate));
    }
}

// The three late instalments of 1,200 at 0% in 12 monthly instalments of 100, paid in one ledger a
// day after the third due date (exact values, 12% a year):
//   1st, 61 days late: 1,200 x 30 days + 100 x 31 days = 12.854794520...
//   2nd, 31 days late: 1,100 x 30 days + 100 x  1 day  = 10.882191780...
//   3rd,  1 day late:  1,000 x  1 day                   =  0.328767123...
// They add up to 1,200 x 61 days = 24.065753424..., where charging the whole principal from each
// due date gave 35.6.
TEST(LendingHelpers, late_interest_of_a_catch_up_charges_each_overdue_second_once)
{
    std::uint32_t const firstDue = 1'000'000;
    std::uint32_t const now = firstDue + (2 * kMonth) + kDay;
    Number const tolerance{1, -12};

    Number const first = lateInterest(Number{1'200}, Number{100}, now, firstDue, kMonth);
    Number const second = lateInterest(Number{1'100}, Number{100}, now, firstDue + kMonth, kMonth);
    Number const third =
        lateInterest(Number{1'000}, Number{100}, now, firstDue + (2 * kMonth), kMonth);

    EXPECT_TRUE(withinTolerance(first, Number{12'854'794'520'547LL, -12}, tolerance)) << first;
    EXPECT_TRUE(withinTolerance(second, Number{10'882'191'780'822LL, -12}, tolerance)) << second;
    EXPECT_TRUE(withinTolerance(third, Number{328'767'123'288LL, -12}, tolerance)) << third;
    EXPECT_TRUE(withinTolerance(
        first + second + third,
        wholePrincipalLateInterest(Number{1'200}, now, firstDue),
        tolerance))
        << first + second + third;
}

// The final instalment repays all the principal, so it pays the whole principal for every overdue
// second, however late.
TEST(LendingHelpers, late_interest_of_the_final_instalment_charges_the_whole_principal)
{
    std::uint32_t const dueDate = 1'000'000;
    std::uint32_t const now = dueDate + (5 * kMonth) + 17;

    EXPECT_TRUE(withinTolerance(
        lateInterest(Number{1'000}, Number{1'000}, now, dueDate, kMonth),
        wholePrincipalLateInterest(Number{1'000}, now, dueDate),
        Number{1, -12}));
}

// An instalment that repays no principal, such as one that is all management fee, pays late
// interest for at most one interval; the next late payment charges the rest.
TEST(LendingHelpers, late_interest_of_an_instalment_without_principal_stops_after_one_interval)
{
    std::uint32_t const dueDate = 1'000'000;

    EXPECT_EQ(
        lateInterest(Number{2}, Number{0}, dueDate + (3 * kMonth), dueDate, kMonth),
        wholePrincipalLateInterest(Number{2}, dueDate + kMonth, dueDate));
}

// The due date plus the interval does not fit in 32 bits. A payment one day late still pays one
// day on the whole principal, and nothing more.
TEST(LendingHelpers, late_interest_does_not_wrap_past_the_32_bit_time_limit)
{
    std::uint32_t const dueDate = 4'000'000'000U;
    std::uint32_t const interval = 400'000'000U;

    EXPECT_EQ(
        lateInterest(Number{1'000}, Number{1'000}, dueDate + kDay, dueDate, interval),
        wholePrincipalLateInterest(Number{1'000}, dueDate + kDay, dueDate));
    EXPECT_EQ(
        lateInterest(Number{1'000}, Number{100}, dueDate + kDay, dueDate, interval),
        wholePrincipalLateInterest(Number{1'000}, dueDate + kDay, dueDate));
}

}  // namespace xrpl
