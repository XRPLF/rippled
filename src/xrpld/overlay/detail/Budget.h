#pragma once

#include <cstddef>

namespace xrpl {

/**
 * Counts what is spent against a limit.
 *
 * Spending stops once the budget is exhausted, so it exceeds the limit by at
 * most the last amount spent.
 */
class Budget
{
public:
    /**
     * @param limit The amount at which the budget is exhausted.
     */
    explicit Budget(std::size_t limit) : limit_(limit)
    {
    }

    /**
     * @return Whether the limit has been reached, so nothing more should be
     *         spent.
     */
    [[nodiscard]] bool
    isExhausted() const
    {
        return spent_ >= limit_;
    }

    /**
     * Count `amount` more as spent.
     *
     * @param amount What was spent.
     */
    void
    spend(std::size_t amount)
    {
        spent_ += amount;
    }

    /**
     * @return The amount spent so far.
     */
    [[nodiscard]] std::size_t
    spent() const
    {
        return spent_;
    }

private:
    std::size_t limit_;
    std::size_t spent_{};
};

}  // namespace xrpl
