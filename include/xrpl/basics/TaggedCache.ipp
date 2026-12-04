#pragma once

#include <xrpl/basics/IntrusivePointer.ipp>
#include <xrpl/basics/Log.h>  // IWYU pragma: keep
#include <xrpl/basics/TaggedCache.h>
#include <xrpl/basics/scope.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <algorithm>
#include <utility>

namespace xrpl {

namespace detail {

// Replace-policy tags selecting how TaggedCache::canonicalizeImpl resolves a
// collision when the key already exists:
//   - ReplaceCached: always replace the cached value with `data`. `data` is
//     never written back and may be const.
//   - ReplaceClient: keep the cached value and write it back into `data` (the
//     client's pointer), which must therefore be writable.
//   - ReplaceDynamically: call the supplied callback to decide per call; `data`
//     is written back when the cached value is kept, so it must be writable.
struct ReplaceCached
{
};

struct ReplaceClient
{
};

struct ReplaceDynamically
{
};

}  // namespace detail

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline TaggedCache<
    Key,
    T,
    IsKeyCache,
    SharedWeakUnionPointer,
    SharedPointerType,
    Hash,
    KeyEqual,
    Mutex>::
    TaggedCache(
        std::string const& name,
        int size,
        ClockType::duration expiration,
        ClockType& clock,
        beast::Journal journal,
        beast::insight::Collector::Ptr const& collector)
    : journal_(journal)
    , clock_(clock)
    , stats_(
          name,
          [this] { collectMetrics(); },
          collector)
    , name_(name)
    , targetSize_(size)
    , targetAge_(expiration)
{
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline auto
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    clock() -> ClockType&
{
    return clock_;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline std::size_t
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    size() const
{
    std::scoped_lock const lock(mutex_);
    return cache_.size();
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline int
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    getCacheSize() const
{
    std::scoped_lock const lock(mutex_);
    return cacheCount_;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline int
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    getTrackSize() const
{
    std::scoped_lock const lock(mutex_);
    return cache_.size();
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline float
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    getHitRate()
{
    std::scoped_lock const lock(mutex_);
    auto const total = static_cast<float>(hits_ + misses_);
    return hits_ * (100.0f / std::max(1.0f, total));
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline void
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    clear()
{
    std::scoped_lock const lock(mutex_);
    cache_.clear();
    cacheCount_ = 0;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline void
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    reset()
{
    std::scoped_lock const lock(mutex_);
    cache_.clear();
    cacheCount_ = 0;
    hits_ = 0;
    misses_ = 0;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class KeyComparable>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    touchIfExists(KeyComparable const& key)
{
    std::scoped_lock const lock(mutex_);
    auto const iter(cache_.find(key));
    if (iter == cache_.end())
    {
        ++misses_;
        return false;
    }
    iter->second.touch(clock_.now());
    ++hits_;
    return true;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline void
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    sweep()
{
    // Keep references to all the stuff we sweep
    // For performance, each worker thread should exit before the swept data
    // is destroyed but still within the main cache lock.
    std::vector<SweptPointersVector> allStuffToSweep(cache_.partitions());

    ClockType::time_point const now(clock_.now());
    ClockType::time_point whenExpire;

    auto const start = std::chrono::steady_clock::now();
    {
        std::scoped_lock const lock(mutex_);

        if (targetSize_ == 0 || (static_cast<int>(cache_.size()) <= targetSize_))
        {
            whenExpire = now - targetAge_;
        }
        else
        {
            whenExpire = now - (targetAge_ * targetSize_ / cache_.size());

            ClockType::duration const minimumAge(std::chrono::seconds(1));
            if (whenExpire > (now - minimumAge))
                whenExpire = now - minimumAge;

            JLOG(journal_.trace())
                << name_ << " is growing fast " << cache_.size() << " of " << targetSize_
                << " aging at " << (now - whenExpire).count() << " of " << targetAge_.count();
        }

        std::vector<std::thread> workers;
        workers.reserve(cache_.partitions());
        std::atomic<int> allRemovals = 0;

        for (std::size_t p = 0; p < cache_.partitions(); ++p)
        {
            workers.push_back(sweepHelper(
                whenExpire, now, cache_.map()[p], allStuffToSweep[p], allRemovals, lock));
        }
        for (std::thread& worker : workers)
            worker.join();

        cacheCount_ -= allRemovals;
    }
    // At this point allStuffToSweep will go out of scope outside the lock
    // and decrement the reference count on each strong pointer.
    JLOG(journal_.debug()) << name_ << " TaggedCache sweep lock duration "
                           << std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - start)
                                  .count()
                           << "ms";
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    del(key_type const& key, bool valid)
{
    // Remove from cache, if !valid, remove from map too. Returns true if removed from cache
    std::scoped_lock const lock(mutex_);

    auto const cit = cache_.find(key);

    if (cit == cache_.end())
        return false;

    Entry& entry = cit->second;

    bool ret = false;

    if (entry.isCached())
    {
        --cacheCount_;
        entry.ptr.convertToWeak();
        ret = true;
    }

    if (!valid || entry.isExpired())
        cache_.erase(cit);

    return ret;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class Policy, class Callback>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    canonicalizeImpl(
        key_type const& key,
        CanonicalizeClientPointerType<Policy> data,
        Policy policy,
        Callback&& replaceCallback)
{
    std::scoped_lock<MutexType> const lock(mutex_);
    return canonicalizeImpl(lock, key, data, policy, std::forward<Callback>(replaceCallback));
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class Policy, class Callback>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    canonicalizeImpl(
        std::scoped_lock<MutexType> const&,
        key_type const& key,
        CanonicalizeClientPointerType<Policy> data,
        [[maybe_unused]] Policy policy,
        [[maybe_unused]] Callback&& replaceCallback)
{
    // Return canonical value, store if needed, refresh in cache
    // Return values: true=we had the data already

    // `Policy` is one of:
    //   - detail::ReplaceCached: always replace the cached value with `data`;
    //     `data` is never written back and may be const.
    //   - detail::ReplaceClient: keep the cached value and write it back into
    //     `data` (the client's pointer), which must therefore be writable.
    //   - detail::ReplaceDynamically: call `replaceCallback` to decide at run
    //     time; `data` must be writable.
    // For the latter two the write-back below requires a mutable `data`, so
    // passing a const argument is a compile error.
    constexpr bool replaceCached = std::is_same_v<Policy, detail::ReplaceCached>;

    auto const cit = cache_.find(key);

    if (cit == cache_.end())
    {
        cache_.emplace(
            std::piecewise_construct,
            std::forward_as_tuple(key),
            std::forward_as_tuple(clock_.now(), data));
        ++cacheCount_;
        return false;
    }

    Entry& entry = cit->second;
    entry.touch(clock_.now());

    auto const shouldReplaceCached = [&] {
        if constexpr (replaceCached)
        {
            return true;
        }
        else if constexpr (std::is_same_v<Policy, detail::ReplaceClient>)
        {
            return false;
        }
        else
        {
            return replaceCallback(entry.ptr.getStrong());
        }
    };

    if (entry.isCached())
    {
        if (shouldReplaceCached())
        {
            entry.ptr = data;
        }
        else if constexpr (!replaceCached)
        {
            data = entry.ptr.getStrong();
        }

        return true;
    }

    auto const cachedData = entry.lock();

    if (cachedData)
    {
        if (shouldReplaceCached())
        {
            entry.ptr = data;
        }
        else if constexpr (!replaceCached)
        {
            entry.ptr.convertToStrong();
            data = cachedData;
        }

        ++cacheCount_;
        return true;
    }

    entry.ptr = data;
    ++cacheCount_;

    return false;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class Callback>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    canonicalize(key_type const& key, SharedPointerType& data, Callback&& replaceCallback)
{
    return canonicalizeImpl(
        key, data, detail::ReplaceDynamically{}, std::forward<Callback>(replaceCallback));
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    canonicalizeReplaceCache(key_type const& key, SharedPointerType const& data)
{
    return canonicalizeImpl(key, data, detail::ReplaceCached{});
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    canonicalizeReplaceClient(key_type const& key, SharedPointerType& data)
{
    return canonicalizeImpl(key, data, detail::ReplaceClient{});
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline SharedPointerType
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    fetch(key_type const& key)
{
    std::scoped_lock<MutexType> const l(mutex_);
    auto ret = initialFetch(key, l);
    if (!ret)
        ++misses_;
    return ret;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class ReturnType>
inline auto
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    insert(key_type const& key, T const& value) -> ReturnType
    requires(!IsKeyCache)
{
    static_assert(
        std::is_same_v<std::shared_ptr<T>, SharedPointerType> ||
        std::is_same_v<intr_ptr::SharedPtr<T>, SharedPointerType>);

    if constexpr (std::is_same_v<std::shared_ptr<T>, SharedPointerType>)
    {
        auto p = std::make_shared<T>(std::cref(value));
        return canonicalizeReplaceClient(key, p);
    }
    if constexpr (std::is_same_v<intr_ptr::SharedPtr<T>, SharedPointerType>)
    {
        auto p = intr_ptr::makeShared<T>(std::cref(value));
        return canonicalizeReplaceClient(key, p);
    }
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class ReturnType>
inline auto
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    insert(key_type const& key) -> ReturnType
    requires IsKeyCache
{
    std::scoped_lock const lock(mutex_);
    ClockType::time_point const now(clock_.now());
    auto [it, inserted] = cache_.emplace(
        std::piecewise_construct, std::forward_as_tuple(key), std::forward_as_tuple(now));
    if (inserted)
    {
        ++cacheCount_;
    }
    else
    {
        it->second.lastAccess = now;
    }
    return inserted;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    retrieve(key_type const& key, T& data)
{
    // retrieve the value of the stored data
    auto const entry = fetch(key);

    if (!entry)
        return false;

    data = *entry;
    return true;
}

/**
 * Allocate a vector with sufficient capacity to hold the contents of a collection
 * without reallocation, unlocking the provided lock while allocating.
 *
 * It is recommended to use this overload only if reusing a vector. The other overload is preferred
 * if using the vector only once.
 *
 * @tparam Vector The type of vector to allocate.
 * @tparam Collection The type of collection to determine the size from.
 * @tparam Lock The type of lock to unlock while allocating.
 *
 * @param result The vector to allocate.
 * @param collection The collection to determine the size from.
 * @param lock The lock to unlock while allocating.
 * @param journal The journal for logging.
 *
 * @note This function assumes that the collection's size can change while the lock is unlocked, and
 * will retry allocation if necessary.
 *
 * @note This function will allocate under lock if it fails to allocate sufficient capacity after a
 * reasonable number of retries.
 */
template <class Vector, class Collection, class Lock>
void
allocateUnlocked(Vector& result, Collection const& collection, Lock& lock, beast::Journal journal)
    requires requires(Collection const c, Vector v, Lock l) {
        v.capacity() < c.size();
        v.reserve(c.size());
        l.unlock();
        l.lock();
    }
{
    // Keep track of how many iterations are needed. Exit the loop if the number of retries gets
    // absurd. (Note that if this somehow ever happens, one more allocation will be done under
    // lock, which is undesirable, but really should be almost impossible.)
    std::size_t allocationIterations = 0;
    for (auto size = collection.size(); result.capacity() < size && allocationIterations < 20;
         size = collection.size())
    {
        ScopeUnlock const unlock(lock);
        if (allocationIterations > 0)
        {
            // LCOV_EXCL_START
            // This is an unusual situation, but if it happens, log it so we can investigate.
            // Testing it would require thread race conditions which is very difficult to reproduce
            // reliably, so this is excluded from coverage.
            JLOG(journal.info())
                << "allocateUnlocked(): Collection grew beyond allocated capacity after "
                << allocationIterations << " prior attempt(s). Have " << result.capacity()
                << ", need " << size << ". Retrying allocation";
            // LCOV_EXCL_STOP
        }
        // Allocate the current size plus a little extra, in case the collection grows while
        // allocating. Each time another allocation is needed, the extra also gets bigger until
        // it ultimately doubles the size + 1.
        constexpr std::size_t baseShift = 5;
        auto const bufferOffset = std::min(allocationIterations, std::size_t{baseShift});
        auto const bufferShift = baseShift - bufferOffset;
        size += (size >> bufferShift) + 1;
        result.reserve(size);
        ++allocationIterations;
    }
    if (result.capacity() < collection.size())
    {
        // LCOV_EXCL_START
        UNREACHABLE("allocateUnlocked(): failed to allocate sufficient capacity");
        result.reserve(collection.size());
        // LCOV_EXCL_STOP
    }
}

/**
 * Allocate a vector with sufficient capacity to hold the contents of a collection
 * without reallocation, unlocking the provided lock while allocating.
 *
 * This overload is preferred. Only use the other one if reusing a vector.
 *
 * @tparam Vector The type of vector to allocate.
 * @tparam Collection The type of collection to determine the size from.
 * @tparam Lock The type of lock to unlock while allocating.
 *
 * @param collection The collection to determine the size from.
 * @param lock The lock to unlock while allocating.
 * @param journal The journal for logging.
 *
 * @return A vector with sufficient capacity to hold the contents of the collection.
 *
 * @note This function assumes that the collection's size can change while the lock is unlocked, and
 * will retry allocation if necessary.
 *
 * @note This function will allocate under lock if it fails to allocate sufficient capacity after a
 * reasonable number of retries.
 */
template <class Vector, class Collection, class Lock>
[[nodiscard]]
Vector
allocateUnlocked(Collection const& collection, Lock& lock, beast::Journal journal)
    requires requires(Collection const c, Vector v, Lock l) {
        v.capacity() < c.size();
        v.reserve(c.size());
        l.unlock();
        l.lock();
    }
{
    Vector result;
    allocateUnlocked(result, collection, lock, journal);
    return result;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline auto
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    getKeys() const -> std::vector<key_type>
{
    using Vector = std::vector<key_type>;
    Vector result;

    if (!forEachKeyPartition([&](Vector const& keys) {
            result.insert_range(result.end(), keys);
            return true;
        }))
    {
        // LCOV_EXCL_START
        // It should be impossible for the callback to return false, but if it does, return an empty
        // vector.
        UNREACHABLE("getKeys(): forEachKeyPartition() callback returned false");
        return {};
        // LCOV_EXCL_STOP
    }

    return result;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class F>
inline bool
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    forEachKeyPartition(F&& f) const
{
    // Slack over the average partition size, as a divisor: 8 adds 1/8. Hash
    // keys spread evenly over the partitions, so this is normally enough for
    // the largest one, and the buffer does not regrow while the mutex is held.
    constexpr std::size_t partitionSlackDivisor = 8;

    // One buffer for the whole walk. clear() keeps the capacity, so it only
    // reallocates for a partition larger than the buffer.
    std::vector<key_type> keys;
    {
        std::size_t perPartition = 0;
        {
            std::scoped_lock const lock(mutex_);
            perPartition = cache_.size() / cache_.partitions();
        }
        // A new allocation is mapped only when it is first written. resize()
        // writes every element, so those page faults happen here, with the
        // mutex released, and not in the copies below.
        keys.resize(perPartition + (perPartition / partitionSlackDivisor));
        keys.clear();
    }
    // partitions() and map() are fixed at construction, so the bound and the
    // indexing need no lock.
    for (std::size_t p = 0; p < cache_.partitions(); ++p)
    {
        keys.clear();
        {
            std::scoped_lock const lock(mutex_);
            auto const& partition = cache_.map()[p];
            keys.reserve(partition.size());
            // allocateUnlocked(keys, partition, lock, journal_);
            for (auto const& entry : partition)
                keys.push_back(entry.first);
        }
        // as_const so the documented `const&` parameter is the enforced one: f
        // must not mutate or move from the buffer the next partition reuses.
        if (!f(std::as_const(keys)))
            return false;
    }
    return true;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline double
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    rate() const
{
    std::scoped_lock const lock(mutex_);
    auto const tot = hits_ + misses_;
    if (tot == 0)
        return 0;
    return double(hits_) / tot;
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class Handler>
inline SharedPointerType
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    fetch(key_type const& digest, Handler const& h)
{
    {
        std::scoped_lock const l(mutex_);
        if (auto ret = initialFetch(digest, l))
            return ret;
    }

    auto const sle = h();
    if (!sle)
        return {};

    std::scoped_lock const l(mutex_);
    ++misses_;
    auto const [it, inserted] = cache_.emplace(digest, Entry(clock_.now(), std::move(sle)));
    if (!inserted)
        it->second.touch(clock_.now());
    return it->second.ptr.getStrong();
}
// End CachedSLEs functions.

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
template <class Callback>
inline void
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    fetchAndModify(key_type const& key, Callback&& callback)
{
    static_assert(
        !IsKeyCache, "fetchAndModify is only supported for value caches, not key-only caches");
    static_assert(
        std::is_same_v<std::shared_ptr<T>, SharedPointerType> ||
            std::is_same_v<intr_ptr::SharedPtr<T>, SharedPointerType>,
        "fetchAndModify requires std::shared_ptr<T> or intr_ptr::SharedPtr<T>");

    std::scoped_lock<MutexType> const lock(mutex_);

    // Same pointer-type dispatch as insert(): the placeholder must have exactly
    // SharedPointerType so canonicalizeImpl can write the cached pointer back.
    SharedPointerType entry = [] {
        if constexpr (std::is_same_v<std::shared_ptr<T>, SharedPointerType>)
        {
            return std::make_shared<T>();
        }
        else
        {
            return intr_ptr::makeShared<T>();
        }
    }();
    canonicalizeImpl(lock, key, entry, detail::ReplaceClient{});

    ALWAYS(
        entry != nullptr, "xrpl::TaggedCache::fetchAndModify : entry present after canonicalize");

    callback(*entry);
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline SharedPointerType
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    initialFetch(key_type const& key, std::scoped_lock<MutexType> const& l)
{
    auto const cit = cache_.find(key);
    if (cit == cache_.end())
        return {};

    Entry& entry = cit->second;
    if (entry.isCached())
    {
        ++hits_;
        entry.touch(clock_.now());
        return entry.ptr.getStrong();
    }
    entry.ptr = entry.lock();
    if (entry.isCached())
    {
        // independent of cache size, so not counted as a hit
        ++cacheCount_;
        entry.touch(clock_.now());
        return entry.ptr.getStrong();
    }

    cache_.erase(cit);
    return {};
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline void
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    collectMetrics()
{
    stats_.size.set(getCacheSize());

    {
        beast::insight::Gauge::value_type hitRate(0);
        {
            std::scoped_lock const lock(mutex_);
            auto const total(hits_ + misses_);
            if (total != 0)
                hitRate = (hits_ * 100) / total;
        }
        stats_.hitRate.set(hitRate);
    }
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline std::thread
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    sweepHelper(
        ClockType::time_point const& whenExpire,
        [[maybe_unused]] ClockType::time_point const& now,
        KeyValueCacheType::MapType& partition,
        SweptPointersVector& stuffToSweep,
        std::atomic<int>& allRemovals,
        std::scoped_lock<std::recursive_mutex> const&)
{
    return std::thread([&, this] {
        int cacheRemovals = 0;
        int mapRemovals = 0;

        // Keep references to all the stuff we sweep
        // so that we can destroy them outside the lock.
        stuffToSweep.reserve(partition.size());
        {
            auto cit = partition.begin();
            while (cit != partition.end())
            {
                if (cit->second.isWeak())
                {
                    // weak
                    if (cit->second.isExpired())
                    {
                        stuffToSweep.emplace_back(std::move(cit->second.ptr));
                        ++mapRemovals;
                        cit = partition.erase(cit);
                    }
                    else
                    {
                        ++cit;
                    }
                }
                else if (cit->second.lastAccess <= whenExpire)
                {
                    // strong, expired
                    ++cacheRemovals;
                    if (cit->second.ptr.useCount() == 1)
                    {
                        stuffToSweep.emplace_back(std::move(cit->second.ptr));
                        ++mapRemovals;
                        cit = partition.erase(cit);
                    }
                    else
                    {
                        // remains weakly cached
                        cit->second.ptr.convertToWeak();
                        ++cit;
                    }
                }
                else
                {
                    // strong, not expired
                    ++cit;
                }
            }
        }

        if (mapRemovals || cacheRemovals)
        {
            JLOG(journal_.debug())
                << "TaggedCache partition sweep " << name_ << ": cache = " << partition.size()
                << "-" << cacheRemovals << ", map-=" << mapRemovals;
        }

        allRemovals += cacheRemovals;
    });
}

template <
    class Key,
    class T,
    bool IsKeyCache,
    class SharedWeakUnionPointer,
    class SharedPointerType,
    class Hash,
    class KeyEqual,
    class Mutex>
inline std::thread
TaggedCache<Key, T, IsKeyCache, SharedWeakUnionPointer, SharedPointerType, Hash, KeyEqual, Mutex>::
    sweepHelper(
        ClockType::time_point const& whenExpire,
        ClockType::time_point const& now,
        KeyOnlyCacheType::MapType& partition,
        SweptPointersVector&,
        std::atomic<int>& allRemovals,
        std::scoped_lock<std::recursive_mutex> const&)
{
    return std::thread([&, this] {
        int cacheRemovals = 0;
        int mapRemovals = 0;

        // Keep references to all the stuff we sweep
        // so that we can destroy them outside the lock.
        {
            auto cit = partition.begin();
            while (cit != partition.end())
            {
                if (cit->second.lastAccess > now)
                {
                    cit->second.lastAccess = now;
                    ++cit;
                }
                else if (cit->second.lastAccess <= whenExpire)
                {
                    // A key-only entry is never held weakly, so an expired one leaves the
                    // cache and the map at the same time.
                    ++cacheRemovals;
                    ++mapRemovals;
                    cit = partition.erase(cit);
                }
                else
                {
                    ++cit;
                }
            }
        }

        if (mapRemovals > 0 || cacheRemovals > 0)
        {
            JLOG(journal_.debug())
                << "TaggedCache partition sweep " << name_ << ": cache = " << partition.size()
                << "-" << cacheRemovals << ", map-=" << mapRemovals;
        }

        allRemovals += cacheRemovals;
    });
}

}  // namespace xrpl
