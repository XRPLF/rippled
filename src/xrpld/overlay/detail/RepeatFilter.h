#pragma once

#include <xrpl/basics/UnorderedContainers.h>

#include <cstddef>

namespace xrpl {

/**
 * Tells the first occurrence of each key in a request apart from its repeats,
 * so a request listing something more than once is served once and its sender
 * can be charged for the repeats.
 *
 * @tparam Key What the request lists.
 * @tparam Set The set the keys seen are kept in.
 */
template <class Key, class Set = HardenedHashSet<Key>>
class RepeatFilter
{
public:
    /**
     * @param expected How many keys are expected, so a hashed set can reserve
     *        room for them.
     */
    explicit RepeatFilter(std::size_t expected = 0)
    {
        if constexpr (requires(Set& set) { set.reserve(expected); })
            seen_.reserve(expected);
    }

    /**
     * Records a key the request lists.
     *
     * @param key A key the request lists.
     * @return Whether this is its first occurrence, as `std::set::insert`
     *         reports. A repeat is remembered, for hasRepeats().
     */
    bool
    insert(Key const& key)
    {
        if (seen_.insert(key).second)
            return true;
        repeated_ = true;
        return false;
    }

    /**
     * @return Whether any key was listed more than once.
     */
    [[nodiscard]] bool
    hasRepeats() const
    {
        return repeated_;
    }

private:
    Set seen_;
    bool repeated_{false};
};

}  // namespace xrpl
