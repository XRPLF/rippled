#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <gtest/gtest.h>
#include <helpers/TxTest.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_set>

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

// Rules with fixLendingProtocolV1_2 enabled or not, and nothing else. Rules keeps a
// reference to its preset set, so the sets are function statics.
Rules
makeRules(bool fixEnabled)
{
    static std::unordered_set<uint256, beast::Uhash<>> const kWithFix{fixLendingProtocolV1_2};
    static std::unordered_set<uint256, beast::Uhash<>> const kWithoutFix{};
    return Rules{fixEnabled ? kWithFix : kWithoutFix};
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

TEST(LendingHelpers, compute_if_representable_returns_the_result)
{
    Number const atRange{static_cast<std::int64_t>(STAmount::kMaxNativeN)};

    auto const result =
        computeIfRepresentable(makeRules(true), [&] { return STAmount{xrpIssue(), atRange}; });

    EXPECT_EQ(result, STAmount(xrpIssue(), atRange));
}

// An XRP amount above 10^17 drops throws AmountOutOfRange. An MPT amount above
// 2^63 - 1 throws std::overflow_error from the conversion to an integer.
// Without the fix both pass through.
TEST(LendingHelpers, compute_if_representable_above_range)
{
    struct Row
    {
        char const* name = nullptr;
        Asset asset;
        Number aboveRange;
        bool overflowError = false;
    };
    Row const rows[] = {
        {
            .name = "XRP",
            .asset = xrpIssue(),
            .aboveRange = Number{static_cast<std::int64_t>(STAmount::kMaxNativeN) + 1},
            .overflowError = false,
        },
        {
            .name = "MPT",
            .asset = MPTIssue{makeMptID(1, AccountID{1})},
            .aboveRange = Number{1, 19},
            .overflowError = true,
        },
    };

    for (auto const& row : rows)
    {
        SCOPED_TRACE(row.name);
        auto const build = [&] { return STAmount{row.asset, row.aboveRange}; };

        EXPECT_FALSE(computeIfRepresentable(makeRules(true), build).has_value());
        if (row.overflowError)
        {
            EXPECT_THROW(
                (void)computeIfRepresentable(makeRules(false), build), std::overflow_error);
        }
        else
        {
            EXPECT_THROW((void)computeIfRepresentable(makeRules(false), build), AmountOutOfRange);
        }
    }
}

TEST(LendingHelpers, compute_if_representable_lets_other_exceptions_through)
{
    auto const failUnrelated = [] -> int { throw std::logic_error("unrelated"); };

    EXPECT_THROW((void)computeIfRepresentable(makeRules(true), failUnrelated), std::logic_error);
}

}  // namespace xrpl
