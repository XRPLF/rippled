#pragma once

#include <xrpl/beast/utility/instrumentation.h>

#include <algorithm>
#include <chrono>
#include <iterator>

namespace xrpl {

/**
 * Possible ledger close time resolutions.
 *
 * Values should not be duplicated.
 * @see getNextLedgerTimeResolution
 */
constexpr std::chrono::seconds kLedgerPossibleTimeResolutions[] = {
    std::chrono::seconds{10},
    std::chrono::seconds{20},
    std::chrono::seconds{30},
    std::chrono::seconds{60},
    std::chrono::seconds{90},
    std::chrono::seconds{120},
};

/**
 * Initial resolution of ledger close time.
 */
constexpr auto kLedgerDefaultTimeResolution = kLedgerPossibleTimeResolutions[2];

/**
 * Close time resolution in genesis ledger
 */
constexpr auto kLedgerGenesisTimeResolution = kLedgerPossibleTimeResolutions[0];

/**
 * How often we increase the close time resolution (in numbers of ledgers)
 */
constexpr auto kIncreaseLedgerTimeResolutionEvery = 8;

/**
 * How often we decrease the close time resolution (in numbers of ledgers)
 */
constexpr auto kDecreaseLedgerTimeResolutionEvery = 1;

/**
 * Whether a close time resolution is one of the protocol's permitted bins.
 *
 * @param resolution The close time resolution to check
 *
 * @return Whether @b resolution is one of @ref kLedgerPossibleTimeResolutions
 */
[[nodiscard]] constexpr bool
isValidTimeResolution(std::chrono::seconds resolution)
{
    return std::ranges::contains(kLedgerPossibleTimeResolutions, resolution);
}

/**
 * Calculates the close time resolution for the specified ledger.
 *
 * The XRPL protocol uses binning to represent time intervals using only one
 * timestamp. This allows servers to derive a common time for the next ledger,
 * without the need for perfectly synchronized clocks.
 * The time resolution (i.e. the size of the intervals) is adjusted dynamically
 * based on what happened in the last ledger, to try to avoid disagreements.
 *
 * @tparam Rep Type representing number of ticks in std::chrono::duration
 * @tparam Period An std::ratio representing tick period in
 *                std::chrono::duration
 * @tparam Seq Unsigned integer-like type corresponding to the ledger sequence
 *             number. It should be comparable to 0 and support modular
 *             division. Built-in and tagged_integers are supported.
 *
 * @param previousResolution the resolution used for the prior ledger
 * @param previousAgree whether consensus agreed on the close time of the prior
 * ledger
 * @param ledgerSeq the sequence number of the new ledger
 *
 * @return The resolution to use for the new ledger, or
 *         @ref kLedgerDefaultTimeResolution if @b previousResolution is not a
 *         valid bin.
 *
 * @pre previousResolution must be a valid bin
 *      from @ref kLedgerPossibleTimeResolutions
 */
template <class Rep, class Period, class Seq>
std::chrono::duration<Rep, Period>
getNextLedgerTimeResolution(
    std::chrono::duration<Rep, Period> previousResolution,
    bool previousAgree,
    Seq ledgerSeq)
{
    XRPL_ASSERT(ledgerSeq != Seq{0}, "xrpl::getNextLedgerTimeResolution : valid ledger sequence");

    // Find the current resolution:
    auto iter = std::ranges::find(kLedgerPossibleTimeResolutions, previousResolution);
    if (iter == std::ranges::end(kLedgerPossibleTimeResolutions))
        return kLedgerDefaultTimeResolution;

    // If we did not previously agree, we try to decrease the resolution to
    // improve the chance that we will agree now.
    if (!previousAgree && (ledgerSeq % Seq{kDecreaseLedgerTimeResolutionEvery} == Seq{0}))
    {
        if (++iter != std::ranges::end(kLedgerPossibleTimeResolutions))
            return *iter;
    }

    // If we previously agreed, we try to increase the resolution to determine
    // if we can continue to agree.
    if (previousAgree && (ledgerSeq % Seq{kIncreaseLedgerTimeResolutionEvery} == Seq{0}))
    {
        if (iter-- != std::ranges::begin(kLedgerPossibleTimeResolutions))
            return *iter;
    }

    return previousResolution;
}

/**
 * Calculates the close time for a ledger, given a close time resolution.
 *
 * @tparam Clock The clock of the time point being rounded
 * @tparam Duration The duration of the time point being rounded
 * @tparam Rep Type representing number of ticks in std::chrono::duration
 * @tparam Period An std::ratio representing tick period in
 *                std::chrono::duration
 *
 * @param closeTime The time to be rounded
 * @param closeResolution The resolution
 *
 * @return @b closeTime rounded to the nearest multiple of @b closeResolution.
 * Rounds up if @b closeTime is midway between multiples of @b closeResolution.
 * Returns @b closeTime unchanged if it is the epoch or @b closeResolution is
 * zero.
 */
template <class Clock, class Duration, class Rep, class Period>
std::chrono::time_point<Clock, Duration>
roundCloseTime(
    std::chrono::time_point<Clock, Duration> closeTime,
    std::chrono::duration<Rep, Period> closeResolution)
{
    using time_point = decltype(closeTime);
    if (closeTime == time_point{} || closeResolution.count() == 0)
        return closeTime;

    closeTime += (closeResolution / 2);
    return closeTime - (closeTime.time_since_epoch() % closeResolution);
}

/**
 * Calculate the effective ledger close time
 *
 * After adjusting the ledger close time based on the current resolution, also
 * ensure it is sufficiently separated from the prior close time.
 *
 * @tparam Clock The clock of the time points involved
 * @tparam Duration The duration of the time points involved
 * @tparam Rep Type representing number of ticks in std::chrono::duration
 * @tparam Period An std::ratio representing tick period in
 *                std::chrono::duration
 *
 * @param closeTime The raw ledger close time
 * @param resolution The current close time resolution
 * @param priorCloseTime The close time of the prior ledger
 *
 * @return @b closeTime rounded by @ref roundCloseTime and separated from
 *         @b priorCloseTime by at least one second, or the epoch if
 *         @b closeTime is the epoch.
 */
template <class Clock, class Duration, class Rep, class Period>
std::chrono::time_point<Clock, Duration>
effCloseTime(
    std::chrono::time_point<Clock, Duration> closeTime,
    std::chrono::duration<Rep, Period> resolution,
    std::chrono::time_point<Clock, Duration> priorCloseTime)
{
    using namespace std::chrono_literals;
    using time_point = decltype(closeTime);

    if (closeTime == time_point{})
        return closeTime;

    return std::max<time_point>(roundCloseTime(closeTime, resolution), (priorCloseTime + 1s));
}

}  // namespace xrpl
