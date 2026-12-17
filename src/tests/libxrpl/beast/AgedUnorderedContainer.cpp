#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/container/aged_unordered_map.h>
#include <xrpl/beast/container/aged_unordered_multimap.h>
#include <xrpl/beast/container/aged_unordered_multiset.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace beast {

namespace {

using Clock = ManualClock<std::chrono::steady_clock>;
using Map = AgedUnorderedMap<std::size_t, std::size_t>;

// More elements than a new container has buckets.
constexpr std::size_t kMany = 10'000;

/**
 * Insert the keys [0, count) into a map, each with its key as the value.
 *
 * @param map The map to fill.
 * @param count The number of keys.
 */
void
fill(Map& map, std::size_t count)
{
    for (auto i = 0uz; i < count; ++i)
        map.emplace(i, i);
}

/**
 * Check that a map has exactly the keys [0, count), each with its key as the value.
 *
 * @param map The map to check.
 * @param count The number of keys.
 */
void
expectFilled(Map const& map, std::size_t count)
{
    ASSERT_EQ(map.size(), count);
    for (auto i = 0uz; i < count; ++i)
    {
        auto const iter = map.find(i);
        ASSERT_NE(iter, map.end()) << i;
        EXPECT_EQ(iter->second, i);
    }
}

// Fewer elements than a new container has buckets for after its first growth.
constexpr std::size_t kFew = 100;

// The seeds of the hash functions of two containers that exchange or assign their state.
constexpr std::size_t kSourceSeed = 0x9e3779b97f4a7c15;
constexpr std::size_t kTargetSeed = 12345;

/**
 * A hash function with state: instances with different seeds put a key in different buckets.
 */
struct SeededHash
{
    std::size_t seed = 0;

    /**
     * Hash a key.
     *
     * @param key The key to hash.
     * @return The hash of the key for the seed of this instance.
     */
    std::size_t
    operator()(std::size_t key) const noexcept
    {
        return key + seed;
    }
};

/**
 * A key equality with state, to identify the instance that a container holds.
 */
struct SeededEqual
{
    std::size_t seed = 0;

    /**
     * Compare two keys.
     *
     * @param lhs The first key.
     * @param rhs The second key.
     * @return Whether the keys are equal.
     */
    bool
    operator()(std::size_t lhs, std::size_t rhs) const noexcept
    {
        return lhs == rhs;
    }
};

using SeededMap =
    AgedUnorderedMap<std::size_t, std::size_t, std::chrono::steady_clock, SeededHash, SeededEqual>;

// The budget of an allocation log that lets each allocation pass.
constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();

/**
 * The storage that the allocators of one container have given out.
 */
struct AllocationLog
{
    // The number of blocks that are allocated and not freed.
    std::size_t live = 0;
    // The number of blocks that the allocators can allocate before one allocation throws.
    std::size_t budget = kNoLimit;
};

/**
 * An allocator with state: it records its blocks in a log, and throws once when the log has no
 * budget.
 *
 * @tparam T The type to allocate.
 */
template <class T>
struct LoggingAllocator
{
    // Required by std::allocator_traits.
    // NOLINTBEGIN(readability-identifier-naming)
    using value_type = T;
    // A copy assignment gives the allocator of the source to the target.
    using propagate_on_container_copy_assignment = std::true_type;
    // NOLINTEND(readability-identifier-naming)

    AllocationLog* log;

    /**
     * @param log The log of this allocator and of its copies.
     */
    explicit LoggingAllocator(AllocationLog& log) : log(&log)
    {
    }

    /**
     * @tparam U The type that the other allocator allocates.
     * @param other The allocator whose log to share.
     */
    template <class U>
    LoggingAllocator(LoggingAllocator<U> const& other) noexcept : log(other.log)
    {
    }

    /**
     * Allocate storage, or throw if the log has no budget. A throw removes the limit.
     *
     * @param count The number of objects.
     * @return The storage.
     */
    T*
    allocate(std::size_t count)
    {
        if (log->budget == 0)
        {
            log->budget = kNoLimit;
            throw std::bad_alloc();
        }
        --log->budget;
        ++log->live;
        return std::allocator<T>().allocate(count);
    }

    /**
     * Free storage.
     *
     * @param pointer The storage.
     * @param count The number of objects.
     */
    void
    deallocate(T* pointer, std::size_t count) noexcept
    {
        --log->live;
        std::allocator<T>().deallocate(pointer, count);
    }

    /**
     * @tparam U The type that the other allocator allocates.
     * @param other The allocator to compare with.
     * @return Whether both allocators use the same log.
     */
    template <class U>
    bool
    operator==(LoggingAllocator<U> const& other) const noexcept
    {
        return log == other.log;
    }
};

using LoggingMap = AgedUnorderedMap<
    std::size_t,
    std::size_t,
    std::chrono::steady_clock,
    std::hash<std::size_t>,
    std::equal_to<std::size_t>,
    LoggingAllocator<std::pair<std::size_t const, std::size_t>>>;

/**
 * Insert the keys [first, last) into a map, each with its key as the value.
 *
 * @tparam Container The type of the map.
 * @param map The map to fill.
 * @param first The first key.
 * @param last The key after the last key.
 */
template <class Container>
void
fillRange(Container& map, std::size_t first, std::size_t last)
{
    for (auto i = first; i < last; ++i)
        map.emplace(i, i);
}

/**
 * Check that a map has exactly the keys [first, last), each with its key as the value.
 *
 * @tparam Container The type of the map.
 * @param map The map to check.
 * @param first The first key.
 * @param last The key after the last key.
 */
template <class Container>
void
expectRange(Container const& map, std::size_t first, std::size_t last)
{
    ASSERT_EQ(map.size(), last - first);
    for (auto i = first; i < last; ++i)
    {
        auto const iter = map.find(i);
        ASSERT_NE(iter, map.end()) << i;
        EXPECT_EQ(iter->second, i);
    }
}

/**
 * Check that a map with the keys [0, count) finds each key, also after it grows to kMany keys.
 *
 * @tparam Container The type of the map.
 * @param map The map to check and to fill.
 * @param count The number of keys in the map.
 */
template <class Container>
void
expectGrowth(Container& map, std::size_t count)
{
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, count));
    fillRange(map, count, kMany);
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kMany));
    EXPECT_LE(map.loadFactor(), map.maxLoadFactor());
}

/**
 * Check the state of the hash function and of the key equality of a map, and that the map works.
 *
 * @param map The map to check and to fill. It has the keys [0, count).
 * @param seed The expected seed of the hash function and of the key equality.
 * @param count The number of keys in the map.
 */
void
expectSeeded(SeededMap& map, std::size_t seed, std::size_t count)
{
    EXPECT_EQ(map.hashFunction().seed, seed);
    EXPECT_EQ(map.keyEq().seed, seed);
    ASSERT_NO_FATAL_FAILURE(expectGrowth(map, count));
}

/**
 * Get the keys of a map from the oldest element to the newest one.
 *
 * @tparam Container The type of the map.
 * @param map The map to read.
 * @return The keys in the order of the age list.
 */
template <class Container>
std::vector<std::size_t>
chronologicalKeys(Container const& map)
{
    std::vector<std::size_t> keys;
    for (auto iter = map.chronological.begin(); iter != map.chronological.end(); ++iter)
        keys.push_back(iter->first);
    return keys;
}

/**
 * A lookup key of another type than the key of a map, which counts its conversions to that key.
 */
struct ProbeKey
{
    std::size_t key;
    // Owned by the test.
    std::size_t* conversions;

    /**
     * @return The key as the key type of a map. Each call adds one to the count.
     */
    operator std::size_t() const
    {
        ++*conversions;
        return key;
    }
};

/**
 * A hash function that also accepts a ProbeKey, with no conversion.
 */
struct TransparentHash
{
    // Read by the container.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using is_transparent = void;

    /**
     * @param key The key to hash.
     * @return The hash of the key.
     */
    std::size_t
    operator()(std::size_t key) const noexcept
    {
        return key;
    }

    /**
     * @param probe The lookup key to hash.
     * @return The hash of its key.
     */
    std::size_t
    operator()(ProbeKey const& probe) const noexcept
    {
        return probe.key;
    }
};

/**
 * A key equality that also accepts a ProbeKey, with no conversion.
 */
struct TransparentEqual
{
    // Read by the container.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using is_transparent = void;

    /**
     * @param lhs The first key.
     * @param rhs The second key.
     * @return Whether the keys are equal.
     */
    bool
    operator()(std::size_t lhs, std::size_t rhs) const noexcept
    {
        return lhs == rhs;
    }

    /**
     * @param probe The lookup key.
     * @param key The key of an element.
     * @return Whether the lookup key has the key of the element.
     */
    bool
    operator()(ProbeKey const& probe, std::size_t key) const noexcept
    {
        return probe.key == key;
    }
};

/**
 * A hash function that puts each key in the same bucket.
 */
struct OneBucketHash
{
    /**
     * @return The same hash for each key.
     */
    std::size_t
    operator()(std::size_t) const noexcept
    {
        return 0;
    }
};

/**
 * A hash function that, as the hash functions of the product do, takes each type and gives a
 * different hash for the same number in another type.
 */
struct SizedHash
{
    /**
     * @tparam T The type of the key.
     * @param key The key to hash.
     * @return A hash that depends on the size of the type.
     */
    template <class T>
    std::size_t
    operator()(T const& key) const noexcept
    {
        return static_cast<std::size_t>(key) + sizeof(T);
    }
};

/**
 * Tells the copies of one hash function whether a further copy throws.
 */
struct CopySwitch
{
    bool fails = false;
};

/**
 * A hash function whose copy constructor throws on request. Its move and its swap do not throw.
 */
struct ThrowingCopyHash
{
    CopySwitch* copies;

    /**
     * @param copies The switch of this hash function and of its copies.
     */
    explicit ThrowingCopyHash(CopySwitch& copies) : copies(&copies)
    {
    }

    /**
     * @param other The hash function to copy.
     */
    ThrowingCopyHash(ThrowingCopyHash const& other) : copies(other.copies)
    {
        if (copies->fails)
            throw std::runtime_error("The copy of the hash function fails.");
    }

    ThrowingCopyHash(ThrowingCopyHash&&) noexcept = default;
    ThrowingCopyHash&
    operator=(ThrowingCopyHash const&) = default;
    ThrowingCopyHash&
    operator=(ThrowingCopyHash&&) noexcept = default;
    ~ThrowingCopyHash() = default;

    /**
     * Hash a key.
     *
     * @param key The key to hash.
     * @return The hash of the key.
     */
    std::size_t
    operator()(std::size_t key) const noexcept
    {
        return key;
    }
};

using ThrowingMap = AgedUnorderedMap<
    std::size_t,
    std::size_t,
    std::chrono::steady_clock,
    ThrowingCopyHash,
    std::equal_to<std::size_t>,
    LoggingAllocator<std::pair<std::size_t const, std::size_t>>>;

using ThrowingMultimap = AgedUnorderedMultimap<
    std::size_t,
    std::size_t,
    std::chrono::steady_clock,
    ThrowingCopyHash,
    std::equal_to<std::size_t>,
    LoggingAllocator<std::pair<std::size_t const, std::size_t>>>;

using ThrowingMultiset = AgedUnorderedMultiset<
    std::size_t,
    std::chrono::steady_clock,
    ThrowingCopyHash,
    std::equal_to<std::size_t>,
    LoggingAllocator<std::size_t>>;

/**
 * Check that an insertion with a hash function that cannot be copied either succeeds, or throws,
 * leaves the container complete and frees its element.
 *
 * @tparam Container The type of the container.
 * @tparam Insert A callable that takes the container and a key.
 * @param insert Inserts an element with the key into the container.
 */
template <class Container, class Insert>
void
expectFailedInsertionIsUndone(Insert const& insert)
{
    Clock clock;
    AllocationLog log;
    CopySwitch copies;
    {
        Container container(
            clock, ThrowingCopyHash(copies), typename Container::AllocatorType(log));
        for (auto i = 0uz; i < kFew; ++i)
            insert(container, i);
        // No insertion below changes the buckets.
        container.reserve(2 * kFew);
        auto const live = log.live;

        // An insertion that does not copy the hash function succeeds.
        auto inserted = 1uz;
        copies.fails = true;
        try
        {
            insert(container, kFew);
        }
        catch (std::runtime_error const&)
        {
            inserted = 0;
        }
        copies.fails = false;

        EXPECT_EQ(log.live, live + inserted);
        EXPECT_EQ(container.size(), kFew + inserted);
        EXPECT_EQ(
            std::distance(container.chronological.begin(), container.chronological.end()),
            kFew + inserted);
        EXPECT_EQ(container.count(kFew), inserted);

        if (inserted == 0)
            insert(container, kFew);
        EXPECT_EQ(container.size(), kFew + 1);
        EXPECT_EQ(container.count(kFew), 1u);
    }
    EXPECT_EQ(log.live, 0u);
}

}  // namespace

TEST(AgedUnorderedContainer, clear_keeps_the_container_usable)
{
    Clock clock;
    Map map(clock);
    fill(map, kMany);

    map.clear();
    EXPECT_TRUE(map.empty());

    fill(map, kMany / 2);
    ASSERT_NO_FATAL_FAILURE(expectFilled(map, kMany / 2));
}

TEST(AgedUnorderedContainer, copy_assignment_to_a_container_with_more_buckets)
{
    Clock clock;
    Map target(clock);
    fill(target, kMany);
    Map source(clock);
    fill(source, 1);

    target = source;
    ASSERT_NO_FATAL_FAILURE(expectFilled(target, 1));
    ASSERT_NO_FATAL_FAILURE(expectFilled(source, 1));

    fill(target, kMany / 2);
    ASSERT_NO_FATAL_FAILURE(expectFilled(target, kMany / 2));
}

TEST(AgedUnorderedContainer, assignment_that_cannot_allocate_keeps_the_container_usable)
{
    Clock clock;
    AllocationLog log;
    LoggingMap::AllocatorType const allocator(log);
    LoggingMap target(clock, allocator);
    for (auto i = 0uz; i < kMany; ++i)
        target.emplace(i, i);
    LoggingMap const source(clock, allocator);

    log.budget = 0;
    EXPECT_THROW(target = source, std::bad_alloc);

    for (auto i = 0uz; i < kMany / 2; ++i)
        target.emplace(i, i);
    EXPECT_EQ(target.size(), kMany / 2);
}

TEST(AgedUnorderedContainer, insertion_that_cannot_allocate_keeps_the_container_usable)
{
    Clock clock;
    AllocationLog log;
    LoggingMap map(clock, LoggingMap::AllocatorType(log));
    for (auto i = 0uz; i < kMany; ++i)
    {
        // The first allocation of an insertion is that of the new buckets, if it needs them.
        log.budget = 0;
        EXPECT_THROW(map.emplace(i, i), std::bad_alloc);
        map.emplace(i, i);
    }

    ASSERT_EQ(map.size(), kMany);
    for (auto i = 0uz; i < kMany; ++i)
        ASSERT_NE(map.find(i), map.end()) << i;
}

TEST(AgedUnorderedContainer, move_assignment_to_a_container_with_more_buckets)
{
    Clock clock;
    Map target(clock);
    fill(target, kMany);
    Map source(clock);
    fill(source, 1);

    target = std::move(source);
    ASSERT_NO_FATAL_FAILURE(expectFilled(target, 1));

    fill(target, kMany / 2);
    ASSERT_NO_FATAL_FAILURE(expectFilled(target, kMany / 2));
}

TEST(AgedUnorderedContainer, swap_exchanges_the_elements_and_the_buckets)
{
    Clock clock;
    Map kept(clock);
    fill(kept, 1);
    {
        Map other(clock);
        fill(other, kMany);

        kept.swap(other);
        ASSERT_NO_FATAL_FAILURE(expectFilled(other, 1));
    }

    ASSERT_NO_FATAL_FAILURE(expectFilled(kept, kMany));
    fill(kept, 2 * kMany);
    ASSERT_NO_FATAL_FAILURE(expectFilled(kept, 2 * kMany));
}

TEST(AgedUnorderedContainer, constructors_keep_the_hash_function)
{
    Clock clock;
    SeededHash const hash{kSourceSeed};
    SeededEqual const equal{kSourceSeed};
    std::vector<std::pair<std::size_t const, std::size_t>> const values{{0, 0}, {1, 1}};

    SeededMap empty(clock, hash, equal);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(empty, kSourceSeed, 0));

    SeededMap range(values.begin(), values.end(), clock, hash, equal);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(range, kSourceSeed, values.size()));

    SeededMap list({{0, 0}, {1, 1}}, clock, hash, equal);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(list, kSourceSeed, values.size()));
}

TEST(AgedUnorderedContainer, copy_construction_copies_the_hash_function)
{
    Clock clock;
    SeededMap source(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(source, 0, kFew);

    SeededMap copy(source);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(copy, kSourceSeed, kFew));

    SeededMap copyWithAllocator(source, source.getAllocator());
    ASSERT_NO_FATAL_FAILURE(expectSeeded(copyWithAllocator, kSourceSeed, kFew));

    ASSERT_NO_FATAL_FAILURE(expectSeeded(source, kSourceSeed, kFew));
}

TEST(AgedUnorderedContainer, move_construction_keeps_the_hash_function_in_both_containers)
{
    Clock clock;
    SeededMap source(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(source, 0, kFew);

    SeededMap moved(std::move(source));
    ASSERT_NO_FATAL_FAILURE(expectSeeded(moved, kSourceSeed, kFew));
    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectSeeded(source, kSourceSeed, 0));

    // NOLINTNEXTLINE(bugprone-use-after-move)
    SeededMap movedWithAllocator(std::move(source), source.getAllocator());
    ASSERT_NO_FATAL_FAILURE(expectSeeded(movedWithAllocator, kSourceSeed, kMany));
    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectSeeded(source, kSourceSeed, 0));
}

TEST(AgedUnorderedContainer, copy_assignment_replaces_the_hash_function)
{
    Clock clock;
    SeededMap target(clock, SeededHash{kTargetSeed}, SeededEqual{kTargetSeed});
    fillRange(target, 0, kMany);
    SeededMap source(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(source, 0, kFew);

    target = source;
    ASSERT_NO_FATAL_FAILURE(expectSeeded(target, kSourceSeed, kFew));
    ASSERT_NO_FATAL_FAILURE(expectSeeded(source, kSourceSeed, kFew));
}

TEST(AgedUnorderedContainer, move_assignment_replaces_the_hash_function)
{
    Clock clock;
    SeededMap target(clock, SeededHash{kTargetSeed}, SeededEqual{kTargetSeed});
    fillRange(target, 0, kMany);
    SeededMap source(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(source, 0, kFew);

    target = std::move(source);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(target, kSourceSeed, kFew));
    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectSeeded(source, kSourceSeed, 0));
}

TEST(AgedUnorderedContainer, initializer_list_assignment_keeps_the_hash_function)
{
    Clock clock;
    SeededMap map(clock, SeededHash{kTargetSeed}, SeededEqual{kTargetSeed});
    fillRange(map, 0, kMany);

    map = {{0, 0}, {1, 1}};
    ASSERT_NO_FATAL_FAILURE(expectSeeded(map, kTargetSeed, 2));
}

TEST(AgedUnorderedContainer, swap_exchanges_the_hash_function)
{
    Clock clock;
    SeededMap first(clock, SeededHash{kTargetSeed}, SeededEqual{kTargetSeed});
    fillRange(first, 0, kMany);
    SeededMap second(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(second, 0, kFew);

    first.swap(second);
    ASSERT_NO_FATAL_FAILURE(expectSeeded(first, kSourceSeed, kFew));
    ASSERT_NO_FATAL_FAILURE(expectSeeded(second, kTargetSeed, kMany));
}

TEST(AgedUnorderedContainer, clear_rehash_and_reserve_keep_the_hash_function)
{
    Clock clock;
    SeededMap map(clock, SeededHash{kSourceSeed}, SeededEqual{kSourceSeed});
    fillRange(map, 0, kFew);

    map.rehash(kMany);
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));
    map.reserve(2 * kMany);
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));
    map.rehash(0);
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));

    map.clear();
    ASSERT_NO_FATAL_FAILURE(expectSeeded(map, kSourceSeed, 0));
}

TEST(AgedUnorderedContainer, moved_from_container_is_empty_and_usable)
{
    Clock clock;
    Map source(clock);
    fill(source, kMany);
    source.maxLoadFactor(4.f);

    Map const target(std::move(source));
    ASSERT_NO_FATAL_FAILURE(expectFilled(target, kMany));
    EXPECT_EQ(target.maxLoadFactor(), 4.f);

    // NOLINTBEGIN(bugprone-use-after-move)
    EXPECT_TRUE(source.empty());
    EXPECT_GT(source.bucketCount(), 0u);
    EXPECT_EQ(source.find(1), source.end());
    EXPECT_EQ(source.count(1), 0u);
    EXPECT_EQ(source.begin(), source.end());
    EXPECT_EQ(source.chronological.begin(), source.chronological.end());
    source.clear();
    source.rehash(0);
    ASSERT_NO_FATAL_FAILURE(expectGrowth(source, 0));

    Map assigned(std::move(source));
    source = assigned;
    ASSERT_NO_FATAL_FAILURE(expectFilled(source, kMany));

    Map const emptied(std::move(source));
    source = std::move(assigned);
    ASSERT_NO_FATAL_FAILURE(expectFilled(source, kMany));
    ASSERT_NO_FATAL_FAILURE(expectGrowth(assigned, 0));
    // NOLINTEND(bugprone-use-after-move)
}

TEST(AgedUnorderedContainer, rehash_and_reserve_of_zero_keep_the_container_usable)
{
    Clock clock;
    {
        Map map(clock);
        map.rehash(0);
        EXPECT_GT(map.bucketCount(), 0u);
        EXPECT_EQ(map.find(1), map.end());
        ASSERT_NO_FATAL_FAILURE(expectGrowth(map, 0));
    }
    {
        Map map(clock);
        map.reserve(0);
        EXPECT_GT(map.bucketCount(), 0u);
        EXPECT_EQ(map.find(1), map.end());
        ASSERT_NO_FATAL_FAILURE(expectGrowth(map, 0));
    }
    {
        Map map(clock);
        fill(map, kMany);
        map.rehash(0);
        map.reserve(0);
        EXPECT_LE(map.loadFactor(), map.maxLoadFactor());
        ASSERT_NO_FATAL_FAILURE(expectFilled(map, kMany));

        map.clear();
        map.rehash(0);
        map.reserve(0);
        EXPECT_GT(map.bucketCount(), 0u);
        ASSERT_NO_FATAL_FAILURE(expectGrowth(map, 0));
    }
}

TEST(AgedUnorderedContainer, rehash_keeps_the_load_factor_below_its_maximum)
{
    Clock clock;
    Map map(clock);
    map.maxLoadFactor(4.f);
    fill(map, 10);

    map.rehash(0);
    EXPECT_LE(map.loadFactor(), map.maxLoadFactor());
    ASSERT_NO_FATAL_FAILURE(expectFilled(map, 10));
}

TEST(AgedUnorderedContainer, maximum_load_factor_only_rises)
{
    Clock clock;
    Map map(clock);
    EXPECT_EQ(map.maxLoadFactor(), 1.f);

    map.maxLoadFactor(0.5f);
    EXPECT_EQ(map.maxLoadFactor(), 1.f);
    map.maxLoadFactor(std::numeric_limits<float>::quiet_NaN());
    EXPECT_EQ(map.maxLoadFactor(), 1.f);
    map.maxLoadFactor(2.f);
    EXPECT_EQ(map.maxLoadFactor(), 2.f);

    ASSERT_NO_FATAL_FAILURE(expectGrowth(map, 0));
}

TEST(AgedUnorderedContainer, swap_exchanges_the_load_factor_and_the_age_order)
{
    using namespace std::chrono_literals;

    Clock clock;
    Map first(clock);
    first.maxLoadFactor(4.f);
    Map second(clock);
    // The age order of each map is not the order of its keys.
    std::vector<std::size_t> const firstKeys{3, 1, 2, 0};
    std::vector<std::size_t> const secondKeys{6, 4, 5};
    for (auto const key : firstKeys)
    {
        first.emplace(key, key);
        clock.advance(1s);
    }
    for (auto const key : secondKeys)
    {
        second.emplace(key, key);
        clock.advance(1s);
    }

    first.swap(second);

    EXPECT_EQ(first.maxLoadFactor(), 1.f);
    EXPECT_EQ(second.maxLoadFactor(), 4.f);
    EXPECT_EQ(chronologicalKeys(first), secondKeys);
    EXPECT_EQ(chronologicalKeys(second), firstKeys);
    EXPECT_EQ(first.size(), secondKeys.size());
    EXPECT_EQ(second.size(), firstKeys.size());

    // Each map grows from its own state and finds each key.
    first.clear();
    second.clear();
    ASSERT_NO_FATAL_FAILURE(expectGrowth(first, 0));
    ASSERT_NO_FATAL_FAILURE(expectGrowth(second, 0));
    EXPECT_EQ(chronologicalKeys(first).size(), kMany);
    EXPECT_EQ(chronologicalKeys(second).size(), kMany);
}

TEST(AgedUnorderedContainer, assignment_takes_the_allocator_of_the_source)
{
    Clock clock;
    AllocationLog targetLog;
    AllocationLog sourceLog;
    {
        LoggingMap target(clock, LoggingMap::AllocatorType(targetLog));
        fillRange(target, 0, kMany);
        LoggingMap source(clock, LoggingMap::AllocatorType(sourceLog));
        fillRange(source, 0, kFew);

        target = source;
        EXPECT_EQ(target.getAllocator(), source.getAllocator());
        EXPECT_EQ(targetLog.live, 0u);
        ASSERT_NO_FATAL_FAILURE(expectGrowth(target, kFew));
        EXPECT_EQ(targetLog.live, 0u);
    }
    EXPECT_EQ(sourceLog.live, 0u);
}

TEST(AgedUnorderedContainer, assignment_that_cannot_allocate_keeps_the_allocator)
{
    Clock clock;
    AllocationLog targetLog;
    AllocationLog sourceLog;
    {
        LoggingMap target(clock, LoggingMap::AllocatorType(targetLog));
        fillRange(target, 0, kMany);
        LoggingMap source(clock, LoggingMap::AllocatorType(sourceLog));
        fillRange(source, 0, kFew);
        auto const sourceLive = sourceLog.live;

        sourceLog.budget = 0;
        EXPECT_THROW(target = source, std::bad_alloc);

        // The buckets and the elements of the target come from one allocator.
        EXPECT_EQ(target.getAllocator(), LoggingMap::AllocatorType(targetLog));
        ASSERT_NO_FATAL_FAILURE(expectGrowth(target, 0));
        EXPECT_EQ(sourceLog.live, sourceLive);
    }
    EXPECT_EQ(targetLog.live, 0u);
    EXPECT_EQ(sourceLog.live, 0u);
}

TEST(AgedUnorderedContainer, move_construction_that_cannot_allocate_keeps_the_source)
{
    Clock clock;
    AllocationLog log;
    {
        LoggingMap source(clock, LoggingMap::AllocatorType(log));
        fillRange(source, 0, kFew);

        log.budget = 0;
        EXPECT_THROW(LoggingMap const moved(std::move(source)), std::bad_alloc);

        // NOLINTNEXTLINE(bugprone-use-after-move)
        ASSERT_NO_FATAL_FAILURE(expectGrowth(source, kFew));
    }
    EXPECT_EQ(log.live, 0u);
}

TEST(AgedUnorderedContainer, erase_by_key_removes_each_element_with_the_key)
{
    Clock clock;
    Map map(clock);
    fill(map, kFew);

    EXPECT_EQ(map.erase(kFew), 0u);
    EXPECT_EQ(map.erase(0), 1u);
    EXPECT_EQ(map.erase(0), 0u);
    EXPECT_EQ(map.find(0), map.end());
    ASSERT_NO_FATAL_FAILURE(expectRange(map, 1, kFew));
    EXPECT_EQ(chronologicalKeys(map).size(), kFew - 1);

    // Each key of the multimap has the same number of elements.
    constexpr std::size_t kKeys = 10;
    constexpr std::size_t kElementsPerKey = kFew / kKeys;
    AgedUnorderedMultimap<std::size_t, std::size_t> multi(clock);
    for (auto i = 0uz; i < kFew; ++i)
        multi.emplace(i % kKeys, i);

    EXPECT_EQ(multi.erase(kKeys), 0u);
    EXPECT_EQ(multi.erase(0), kElementsPerKey);
    EXPECT_EQ(multi.erase(0), 0u);
    EXPECT_EQ(multi.count(0), 0u);
    EXPECT_EQ(multi.count(1), kElementsPerKey);
    EXPECT_EQ(multi.size(), kFew - kElementsPerKey);
    EXPECT_EQ(chronologicalKeys(multi).size(), kFew - kElementsPerKey);
}

TEST(AgedUnorderedContainer, constructor_that_cannot_allocate_frees_its_elements)
{
    Clock clock;
    AllocationLog sourceLog;
    LoggingMap source(clock, LoggingMap::AllocatorType(sourceLog));
    fillRange(source, 0, kFew);
    std::vector<std::pair<std::size_t const, std::size_t>> const values(
        source.begin(), source.end());
    // The buckets and some of the elements, but not each element.
    constexpr std::size_t kBudget = kFew / 2;

    {
        AllocationLog log;
        log.budget = kBudget;
        EXPECT_THROW(LoggingMap const copy(source, LoggingMap::AllocatorType(log)), std::bad_alloc);
        EXPECT_EQ(log.live, 0u);
    }
    {
        AllocationLog log;
        log.budget = kBudget;
        EXPECT_THROW(
            LoggingMap const range(
                values.begin(), values.end(), clock, LoggingMap::AllocatorType(log)),
            std::bad_alloc);
        EXPECT_EQ(log.live, 0u);
    }
    {
        AllocationLog log;
        log.budget = kBudget;
        EXPECT_THROW(
            LoggingMap const moved(std::move(source), LoggingMap::AllocatorType(log)),
            std::bad_alloc);
        EXPECT_EQ(log.live, 0u);
        // NOLINTNEXTLINE(bugprone-use-after-move)
        ASSERT_NO_FATAL_FAILURE(expectRange(source, 0, kFew));
    }
    {
        sourceLog.budget = kBudget;
        auto const live = sourceLog.live;
        EXPECT_THROW(LoggingMap const copy(source), std::bad_alloc);
        EXPECT_EQ(sourceLog.live, live);
    }
}

TEST(AgedUnorderedContainer, rehash_rounds_the_bucket_count_up)
{
    // With a maximum load factor just below kLoad, kLoad elements for each bucket of a new
    // container need more buckets.
    constexpr std::size_t kLoad = 4;
    Clock clock;
    Map map(clock);
    auto const buckets = map.bucketCount();
    map.maxLoadFactor(std::nextafter(static_cast<float>(kLoad), 0.f));
    fill(map, kLoad * buckets);

    map.rehash(0);
    EXPECT_GT(map.bucketCount(), buckets);
    EXPECT_LE(map.loadFactor(), map.maxLoadFactor());
    ASSERT_NO_FATAL_FAILURE(expectFilled(map, kLoad * buckets));
}

TEST(AgedUnorderedContainer, transparent_functions_get_the_lookup_key_unchanged)
{
    Clock clock;
    AgedUnorderedMap<
        std::size_t,
        std::size_t,
        std::chrono::steady_clock,
        TransparentHash,
        TransparentEqual>
        map(clock);
    fillRange(map, 0, kFew);
    std::size_t conversions = 0;
    ProbeKey const present{.key = 1, .conversions = &conversions};
    ProbeKey const absent{.key = kFew, .conversions = &conversions};

    {
        auto const found = map.find(present);
        ASSERT_NE(found, map.end());
        EXPECT_EQ(found->second, present.key);
    }
    {
        auto const foundConst = std::as_const(map).find(present);
        ASSERT_NE(foundConst, std::as_const(map).end());
        EXPECT_EQ(foundConst->second, present.key);
    }
    EXPECT_EQ(map.find(absent), map.end());
    EXPECT_EQ(map.count(present), 1u);
    EXPECT_EQ(map.equalRange(present).first, map.find(present));
    EXPECT_EQ(map.at(present), present.key);
    EXPECT_EQ(map.erase(present), 1u);
    EXPECT_EQ(map.count(present), 0u);
    EXPECT_EQ(conversions, 0u);
}

TEST(AgedUnorderedContainer, other_functions_get_the_lookup_key_as_the_key_type)
{
    Clock clock;
    std::size_t conversions = 0;
    ProbeKey const present{.key = 1, .conversions = &conversions};
    {
        // Each element is in one bucket, so a lookup compares the key more than once.
        AgedUnorderedMap<std::size_t, std::size_t, std::chrono::steady_clock, OneBucketHash> map(
            clock);
        fillRange(map, 0, kFew);
        ASSERT_EQ(map.bucketSize(map.bucket(present.key)), kFew);

        auto const found = map.find(present);
        ASSERT_NE(found, map.end());
        EXPECT_EQ(found->second, present.key);
        EXPECT_EQ(conversions, 1u);
        EXPECT_EQ(map.erase(present), 1u);
        EXPECT_EQ(conversions, 2u);
    }
    {
        AgedUnorderedMap<std::size_t, std::size_t, std::chrono::steady_clock, SizedHash> map(clock);
        fillRange(map, 0, kFew);
        ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));

        auto const found = map.find(1);
        ASSERT_NE(found, map.end());
        EXPECT_EQ(found->second, 1u);
        EXPECT_EQ(map.count(1), 1u);
        EXPECT_EQ(map.at(1), 1u);
        EXPECT_EQ(map.erase(1), 1u);
    }
    {
        // The key equality accepts each type and the hash function does not say that it does.
        AgedUnorderedMap<
            std::size_t,
            std::size_t,
            std::chrono::steady_clock,
            SizedHash,
            std::equal_to<>>
            map(clock);
        fillRange(map, 0, kFew);
        ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));

        ASSERT_NE(map.find(1), map.end());
        EXPECT_EQ(map.count(1), 1u);
        EXPECT_EQ(map.equalRange(1).first, map.find(1));
        EXPECT_EQ(map.at(1), 1u);
        EXPECT_EQ(map.touch(1), 1u);
        EXPECT_EQ(map.erase(1), 1u);
    }
}

TEST(AgedUnorderedContainer, failed_insertion_with_unique_keys_frees_its_element)
{
    using Value = ThrowingMap::ValueType;

    expectFailedInsertionIsUndone<ThrowingMap>(
        [](ThrowingMap& map, std::size_t key) { map.emplace(key, key); });
    expectFailedInsertionIsUndone<ThrowingMap>(
        [](ThrowingMap& map, std::size_t key) { map.emplaceHint(map.cend(), key, key); });
    expectFailedInsertionIsUndone<ThrowingMap>(
        [](ThrowingMap& map, std::size_t key) { map.insert(Value(key, key)); });
    expectFailedInsertionIsUndone<ThrowingMap>([](ThrowingMap& map, std::size_t key) {
        Value const value(key, key);
        map.insert(value);
    });
    expectFailedInsertionIsUndone<ThrowingMap>(
        [](ThrowingMap& map, std::size_t key) { map[key] = key; });
}

TEST(AgedUnorderedContainer, failed_insertion_with_equal_keys_frees_its_element)
{
    using Value = ThrowingMultimap::ValueType;

    expectFailedInsertionIsUndone<ThrowingMultimap>(
        [](ThrowingMultimap& map, std::size_t key) { map.emplace(key, key); });
    expectFailedInsertionIsUndone<ThrowingMultimap>([](ThrowingMultimap& map, std::size_t key) {
        Value const value(key, key);
        map.insert(value);
    });
    expectFailedInsertionIsUndone<ThrowingMultimap>([](ThrowingMultimap& map, std::size_t key) {
        std::vector<Value> const values{Value(key, key)};
        map.insert(values.begin(), values.end());
    });
    expectFailedInsertionIsUndone<ThrowingMultiset>([](ThrowingMultiset& set, std::size_t key) {
        // The move selects the overload for a value that is not kept.
        // NOLINTNEXTLINE(performance-move-const-arg)
        set.insert(std::move(key));
    });
}

TEST(AgedUnorderedContainer, failed_lookup_keeps_the_container)
{
    Clock clock;
    AllocationLog log;
    CopySwitch copies;
    {
        ThrowingMap map(clock, ThrowingCopyHash(copies), ThrowingMap::AllocatorType(log));
        fillRange(map, 0, kFew);

        // A function that does not copy the hash function succeeds.
        auto const attempt = [](auto const& function) {
            try
            {
                function();
            }
            catch (std::runtime_error const&)  // NOLINT(bugprone-empty-catch)
            {
            }
        };
        auto erased = 0uz;
        copies.fails = true;
        attempt([&] { std::ignore = map.find(0); });
        attempt([&] { std::ignore = map.count(0); });
        attempt([&] { std::ignore = map.equalRange(0); });
        attempt([&] { std::ignore = map.at(0); });
        attempt([&] { erased = map.erase(0); });
        copies.fails = false;

        ASSERT_NO_FATAL_FAILURE(expectRange(map, erased, kFew));
    }
    EXPECT_EQ(log.live, 0u);
}

TEST(AgedUnorderedContainer, removal_does_not_copy_the_hash_function)
{
    Clock clock;
    AllocationLog log;
    CopySwitch copies;
    {
        ThrowingMap map(clock, ThrowingCopyHash(copies), ThrowingMap::AllocatorType(log));
        fillRange(map, 0, kFew);
        auto const first = map.find(0);
        auto const second = map.find(1);
        ASSERT_NE(first, map.end());
        ASSERT_NE(second, map.end());

        // The destructor removes each element, so a removal must not throw.
        copies.fails = true;
        map.touch(first);
        map.erase(first);
        map.erase(second, map.end());
        map.clear();
        copies.fails = false;

        EXPECT_TRUE(map.empty());
        fillRange(map, 0, kFew);
        ASSERT_NO_FATAL_FAILURE(expectRange(map, 0, kFew));

        // The destructor runs here with a hash function that cannot be copied.
        copies.fails = true;
    }
    EXPECT_EQ(log.live, 0u);
}

}  // namespace beast
