#include <xrpld/overlay/detail/Budget.h>

#include <gtest/gtest.h>

#include <cstddef>

namespace xrpl {

namespace {

constexpr std::size_t kLimit{1'000};

}  // namespace

TEST(Budget, nothing_spent_is_not_exhausted)
{
    auto const budget = Budget{kLimit};
    EXPECT_FALSE(budget.isExhausted());
    EXPECT_EQ(budget.spent(), 0u);
}

TEST(Budget, amounts_spent_are_counted)
{
    auto budget = Budget{kLimit};
    budget.spend(100);
    budget.spend(23);
    EXPECT_EQ(budget.spent(), 123u);
}

TEST(Budget, is_exhausted_at_the_limit_and_not_before)
{
    auto budget = Budget{kLimit};
    budget.spend(kLimit - 1);
    EXPECT_FALSE(budget.isExhausted());

    budget.spend(1);
    EXPECT_TRUE(budget.isExhausted());
    EXPECT_EQ(budget.spent(), kLimit);
}

TEST(Budget, the_amount_that_exhausts_it_is_counted_in_full)
{
    // Spending stops once the budget is exhausted, so the last amount can take it past the limit.
    auto budget = Budget{kLimit};
    budget.spend(kLimit - 1);
    budget.spend(std::size_t{4096});
    EXPECT_TRUE(budget.isExhausted());
    EXPECT_EQ(budget.spent(), kLimit - 1 + 4096);
}

TEST(Budget, a_zero_limit_is_exhausted_at_once)
{
    auto const budget = Budget{0};
    EXPECT_TRUE(budget.isExhausted());
}

}  // namespace xrpl
