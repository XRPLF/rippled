#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STAmount.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace xrpl::detail {

/**
 * What checkTrustLineRippling's walk found.
 */
struct TrustLineRippling
{
    /**
     * The last entry inspected and the page holding it, to resume after, if entries remain.
     */
    std::optional<std::pair<UInt256, std::uint64_t>> next;

    /**
     * How many owner directory entries were inspected.
     */
    std::size_t entries{};
};

/**
 * Report the trust lines in an account's owner directory whose no ripple flag
 * does not suit the account's role.
 *
 * The noripple_check handler's owner directory walk, declared here so tests
 * can call it directly.
 *
 * @param ledger The ledger to read.
 * @param accountID The account whose owner directory is walked.
 * @param roleGateway `true` to check the account as a gateway, `false` as a user.
 * @param startAfter The entry to resume after, or zero to start at the beginning.
 * @param startHint The owner directory page holding `startAfter`.
 * @param limit The maximum number of problems to report. Must not be zero;
 *              zero is treated as one.
 * @param maxEntries The maximum number of owner directory entries to inspect,
 *                   whether or not they are problems. Must not be zero;
 *                   zero is treated as one.
 * @param onProblem Invoked for each problem, in directory order, with its
 *                  message, the account's side of the trust line limit,
 *                  issued by the peer, and whether the line currently has the
 *                  no ripple flag set. Must not be empty.
 * @return Where to resume, if the walk stopped with entries remaining, and how
 *         many entries it inspected.
 */
[[nodiscard]] TrustLineRippling
checkTrustLineRippling(
    ReadView const& ledger,
    AccountID const& accountID,
    bool roleGateway,
    UInt256 const& startAfter,
    std::uint64_t startHint,
    std::uint32_t limit,
    std::size_t maxEntries,
    std::function<
        void(std::string const& message, STAmount const& limitAmount, bool noRipple)> const&
        onProblem);

}  // namespace xrpl::detail
