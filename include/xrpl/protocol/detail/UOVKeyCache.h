#pragma once

#include <xrpl/basics/Mutex.hpp>
#include <xrpl/protocol/UOVKey.h>

#include <cstddef>
#include <iterator>
#include <list>
#include <map>
#include <utility>

namespace xrpl::uov::detail {

// LRU cache of expanded keys of a bounded size, indexed by the id of each key.
//
// Expanding a compressed key is most of the cost of a verification (27 of
// 53 µs with NEON, 4,350 of 5,098 µs portable, on an Apple M3 Max). Active
// accounts verify with the same few keys over and over, so the cache saves
// the expansion for them. An entry is shared with the verifications using
// it, so the lock is not held while one runs and an eviction does not free a
// key in use.
//
// With the lock held, no function allocates and none frees an expansion: an
// entry is built before the lock is taken and an evicted entry is destroyed
// after it is released. The index is a std::map so that a node built outside
// the lock enters with no allocation and no rehash.
template <class Key>
class KeyCache
{
private:
    struct Entry
    {
        Key key;
        ExpandedKey expanded;
    };

    using Lru = std::list<Entry>;
    using Index = std::map<Key, typename Lru::iterator>;

    struct State
    {
        Lru lru;
        Index index;
    };

    std::size_t const capacity_;
    Mutex<State> state_;

public:
    explicit KeyCache(std::size_t capacity) : capacity_(capacity)
    {
    }

    // The expansion held for `id`, which becomes the most recently used; null when none is held.
    ExpandedKey
    find(Key const& id)
    {
        auto state = state_.lock();
        auto const it = state->index.find(id);
        if (it == state->index.end())
            return {};
        state->lru.splice(state->lru.begin(), state->lru, it->second);
        return it->second->expanded;
    }

    bool
    contains(Key const& id)
    {
        return state_.lock()->index.contains(id);
    }

    // Hold `key` for `id` unless an expansion is held for it already. The
    // least recently used entries beyond the capacity are dropped.
    //
    // Returns the expansion the cache holds for `id` after the call: `key`,
    // or the one that was there before.
    ExpandedKey
    insert(Key const& id, ExpandedKey const& key)
    {
        Lru entry;
        entry.push_back(Entry{.key = id, .expanded = key});
        Index single;
        single.emplace(id, entry.begin());
        auto node = single.extract(single.begin());

        Lru evicted;
        Index evictedIndex;

        auto state = state_.lock();
        if (auto const it = state->index.find(id); it != state->index.end())
            return it->second->expanded;
        state->lru.splice(state->lru.begin(), entry);
        node.mapped() = state->lru.begin();
        state->index.insert(std::move(node));
        while (state->lru.size() > capacity_)
        {
            evictedIndex.insert(state->index.extract(state->lru.back().key));
            evicted.splice(evicted.begin(), state->lru, std::prev(state->lru.end()));
        }
        return key;
    }
};

}  // namespace xrpl::uov::detail
