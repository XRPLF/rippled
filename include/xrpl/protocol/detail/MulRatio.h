#pragma once

#include <cstdint>

namespace xrpl::detail {

/**
 * Returns value * num / den, computed exactly and rounded as requested.
 *
 * Shared by mulRatio for XRPAmount and MPTAmount, which both hold a
 * std::int64_t.
 *
 * @param overflowMsg The message of the std::overflow_error.
 *
 * @throws std::runtime_error if den is zero.
 * @throws std::overflow_error if the result is above the largest
 *     std::int64_t, or, with fixLendingProtocolV1_2, below the smallest.
 *     Without the amendment a result below the smallest std::int64_t is
 *     returned as the smallest.
 */
std::int64_t
mulRatioInt64(
    std::int64_t value,
    std::uint32_t num,
    std::uint32_t den,
    bool roundUp,
    char const* overflowMsg);

}  // namespace xrpl::detail
