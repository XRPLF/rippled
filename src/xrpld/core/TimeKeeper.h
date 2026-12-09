#pragma once

#include <xrpl/basics/chrono.h>
#include <xrpl/beast/clock/abstract_clock.h>

#include <atomic>
#include <chrono>

namespace xrpl {

/**
 * Manages various times used by the server.
 */
class TimeKeeper : public beast::AbstractClock<NetClock>
{
private:
    std::atomic<std::chrono::seconds> closeOffset_;

public:
    ~TimeKeeper() override = default;

    /**
     * The server's estimate of the current network time.
     *
     * It's possible for servers to have a different value for network
     * time, especially if they do not use some external mechanism for
     * time synchronization (e.g. NTP or SNTP). This is fine.
     *
     * This estimate is not directly visible to other servers over the
     * protocol, but it is possible for them to make an educated guess
     * if this server publishes proposals or validations.
     *
     * @return The current network time, using the server's clock.
     *
     * @see NetClock for the epoch and representation of network time.
     */
    [[nodiscard]] time_point
    now() const override
    {
        // This is not NetClock::from_sys(), which throws for a system clock
        // outside the range of network time: here such a time wraps.
        auto const sinceEpoch = std::chrono::system_clock::now() - NetClock::to_sys(time_point{});
        return time_point{std::chrono::duration_cast<duration>(sinceEpoch)};
    }

    /**
     * Returns the predicted close time, in network time.
     *
     * The predicted close time represents the notional "center" of the
     * network. Each server assumes that its clock is correct and tries
     * to pull the close time towards its measure of network time.
     */
    [[nodiscard]] time_point
    closeTime() const
    {
        return now() + closeOffset_.load();
    }

    // This may return a negative value
    [[nodiscard]] std::chrono::seconds
    closeOffset() const
    {
        return closeOffset_.load();
    }

    /**
     * Adjust the close time, based on the network's view of time.
     */
    std::chrono::seconds
    adjustCloseTime(std::chrono::seconds by)
    {
        using namespace std::chrono_literals;

        auto offset = closeOffset_.load();

        if (by == 0s && offset == 0s)
            return offset;

        // The close time adjustment is serialized externally to this
        // code. The compare/exchange only serves as a weak check and
        // should not fail. Even if it does, it's safe to simply just
        // skip the adjustment.
        closeOffset_.compare_exchange_strong(offset, [by, offset] {
            // Ignore small offsets and push the close time
            // towards our wall time.
            if (by > 1s)
                return offset + ((by + 3s) / 4);

            if (by < -1s)
                return offset + ((by - 3s) / 4);

            return (offset * 3) / 4;
        }());

        return closeOffset_.load();
    }
};

}  // namespace xrpl
