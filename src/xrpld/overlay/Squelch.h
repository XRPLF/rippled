#pragma once

#include <xrpld/overlay/ReduceRelayCommon.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/UnorderedContainers.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/protocol/PublicKey.h>

#include <chrono>
#include <cstdint>

namespace xrpl::reduce_relay {

/**
 * Outcome of Squelch::addSquelch
 */
enum class AddSquelchResult : std::uint8_t {
    Added,            // squelch stored or refreshed
    InvalidDuration,  // duration outside the allowed range, squelch removed
    LimitReached,     // kMaxSquelchedValidators already squelched
};

/**
 * Maintains squelching of relaying messages from validators
 */
template <typename ClockType>
class Squelch
{
    using time_point = ClockType::time_point;

public:
    explicit Squelch(beast::Journal journal) : journal_(journal)
    {
    }
    virtual ~Squelch() = default;

    /**
     * Squelch validation/proposal relaying for the validator
     * @param validator The validator's public key
     * @param squelchDuration Squelch duration in seconds
     * @return Added on success, InvalidDuration if the duration is out of
     *         range, LimitReached if the validator is new and
     *         kMaxSquelchedValidators are already squelched
     */
    AddSquelchResult
    addSquelch(PublicKey const& validator, std::chrono::seconds const& squelchDuration);

    /**
     * Remove the squelch
     * @param validator The validator's public key
     */
    void
    removeSquelch(PublicKey const& validator);

    /**
     * Remove expired squelch
     * @param validator Validator's public key
     * @return true if removed or doesn't exist, false if still active
     */
    bool
    expireSquelch(PublicKey const& validator);

private:
    /**
     * Remove every expired squelch to make room for a new one once the
     * map is full. Squelches are otherwise only removed when a message
     * from the squelched validator is about to be sent.
     */
    void
    expireSquelches();

    /**
     * Maintains the list of squelched relaying to downstream peers.
     * Expiration time is included in the TMSquelch message.
     */
    HashMap<PublicKey, time_point> squelched_;
    beast::Journal const journal_;
};

template <typename ClockType>
AddSquelchResult
Squelch<ClockType>::addSquelch(
    PublicKey const& validator,
    std::chrono::seconds const& squelchDuration)
{
    if (squelchDuration < kMinUnsquelchExpire || squelchDuration > kMaxUnsquelchExpirePeers)
    {
        JLOG(journal_.error()) << "squelch: invalid squelch duration " << squelchDuration.count();

        // unsquelch if invalid duration
        removeSquelch(validator);

        return AddSquelchResult::InvalidDuration;
    }

    auto const expire = ClockType::now() + squelchDuration;

    if (auto const it = squelched_.find(validator); it != squelched_.end())
    {
        it->second = expire;
        return AddSquelchResult::Added;
    }

    if (squelched_.size() >= kMaxSquelchedValidators)
        expireSquelches();

    if (squelched_.size() >= kMaxSquelchedValidators)
    {
        JLOG(journal_.debug()) << "squelch: too many squelched validators " << squelched_.size();
        return AddSquelchResult::LimitReached;
    }

    squelched_.emplace(validator, expire);
    return AddSquelchResult::Added;
}

template <typename ClockType>
void
Squelch<ClockType>::removeSquelch(PublicKey const& validator)
{
    squelched_.erase(validator);
}

template <typename ClockType>
bool
Squelch<ClockType>::expireSquelch(PublicKey const& validator)
{
    auto const now = ClockType::now();

    auto const& it = squelched_.find(validator);
    if (it == squelched_.end())
        return true;
    if (it->second > now)
        return false;

    // squelch expired
    squelched_.erase(it);

    return true;
}

template <typename ClockType>
void
Squelch<ClockType>::expireSquelches()
{
    auto const now = ClockType::now();

    std::erase_if(squelched_, [&now](auto const& entry) { return entry.second <= now; });
}

}  // namespace xrpl::reduce_relay
