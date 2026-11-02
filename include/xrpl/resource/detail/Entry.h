#pragma once

#include <xrpl/basics/DecayingSample.h>
#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/beast/core/List.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/resource/detail/Key.h>
#include <xrpl/resource/detail/Tuning.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <ostream>
#include <string>

namespace xrpl::resource {

using ClockType = beast::AbstractClock<std::chrono::steady_clock>;

// An entry in the table
// VFALCO DEPRECATED using boost::intrusive list
struct Entry : public beast::List<Entry>::Node
{
    Entry() = delete;

    /**
     * @param now Construction time of Entry.
     */
    explicit Entry(ClockType::time_point const now) : refcount(0), localSample(now), remoteSum(0)
    {
    }

    [[nodiscard]] std::string
    toString() const
    {
        return getFingerprint(key->address, publicKey);
    }

    /**
     * Returns `true` if this connection should have no
     * resource limits applied--it is still possible for certain RPC commands
     * to be forbidden, but that depends on Role.
     */
    [[nodiscard]] bool
    isUnlimited() const
    {
        return key->kind == Kind::Unlimited;
    }

    // Balance including remote contributions
    int
    balance(ClockType::time_point const now)
    {
        return clampBalance(localSample.value(now) + remoteSum);
    }

    // Balance excluding remote contributions, clamped to the int range
    [[nodiscard]] int
    localBalance(ClockType::time_point const now)
    {
        return clampBalance(localSample.value(now));
    }

    // Remote contributions only, clamped to the int range
    [[nodiscard]] int
    remoteBalance() const
    {
        return clampBalance(remoteSum);
    }

    // Add a charge and return normalized balance
    // including contributions from imports.
    int
    add(int charge, ClockType::time_point const now)
    {
        return clampBalance(localSample.add(charge, now) + remoteSum);
    }

    // The public key of the peer
    std::optional<PublicKey> publicKey;

    // Back pointer to the map key (bit of a hack here)
    Key const* key{};

    // Number of Consumer references
    int refcount;

    // Exponentially decaying balance of resource consumption
    DecayingSample<kDecayWindowSeconds, ClockType> localSample;

    // Normalized balance contribution from imports
    std::int64_t remoteSum;

    // Time of the last warning
    ClockType::time_point lastWarningTime;

    // For inactive entries, time after which this entry will be erased
    ClockType::time_point whenExpires;

private:
    // Clamps a 64-bit balance to the int range
    static int
    clampBalance(std::int64_t balance)
    {
        return static_cast<int>(std::clamp<std::int64_t>(
            balance, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
    }
};

inline std::ostream&
operator<<(std::ostream& os, Entry const& v)
{
    os << v.toString();
    return os;
}

}  // namespace xrpl::resource
