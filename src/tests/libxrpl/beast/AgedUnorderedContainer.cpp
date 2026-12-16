#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/container/aged_unordered_map.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <new>
#include <utility>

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

/**
 * An allocator that throws std::bad_alloc on request.
 *
 * @tparam T The type to allocate.
 */
template <class T>
struct FailingAllocator
{
    // Required by std::allocator_traits.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using value_type = T;

    // Owned by the test, which sets it to make the next allocation throw.
    bool* failNextAllocation;

    /**
     * Construct an allocator that reads the flag of a test.
     *
     * @param failNextAllocation The flag that makes the next allocation throw.
     */
    explicit FailingAllocator(bool* failNextAllocation) noexcept
        : failNextAllocation(failNextAllocation)
    {
    }

    /**
     * Construct an allocator that shares the flag of another allocator.
     *
     * @tparam U The type that the other allocator allocates.
     * @param other The allocator whose flag to share.
     */
    template <class U>
    FailingAllocator(FailingAllocator<U> const& other) noexcept
        : failNextAllocation(other.failNextAllocation)
    {
    }

    /**
     * Allocate storage, or throw if the flag is set.
     *
     * @param count The number of objects.
     * @return The storage.
     */
    T*
    allocate(std::size_t count)
    {
        if (std::exchange(*failNextAllocation, false))
            throw std::bad_alloc();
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
        std::allocator<T>().deallocate(pointer, count);
    }

    /**
     * Compare with another allocator.
     *
     * @tparam U The type that the other allocator allocates.
     * @param other The allocator to compare with.
     * @return Whether the two allocators share one flag.
     */
    template <class U>
    bool
    operator==(FailingAllocator<U> const& other) const noexcept
    {
        return failNextAllocation == other.failNextAllocation;
    }
};

using FailingMapAllocator = FailingAllocator<std::pair<std::size_t const, std::size_t>>;
using FailingMap = AgedUnorderedMap<
    std::size_t,
    std::size_t,
    std::chrono::steady_clock,
    std::hash<std::size_t>,
    std::equal_to<std::size_t>,
    FailingMapAllocator>;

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
    auto failNextAllocation = false;
    FailingMapAllocator const allocator(&failNextAllocation);
    FailingMap target(clock, allocator);
    for (auto i = 0uz; i < kMany; ++i)
        target.emplace(i, i);
    FailingMap const source(clock, allocator);

    failNextAllocation = true;
    EXPECT_THROW(target = source, std::bad_alloc);

    for (auto i = 0uz; i < kMany / 2; ++i)
        target.emplace(i, i);
    EXPECT_EQ(target.size(), kMany / 2);
}

TEST(AgedUnorderedContainer, insertion_that_cannot_allocate_keeps_the_container_usable)
{
    Clock clock;
    auto failNextAllocation = false;
    FailingMap map(clock, FailingMapAllocator(&failNextAllocation));
    for (auto i = 0uz; i < kMany; ++i)
    {
        // The first allocation of an insertion is that of the new buckets, if it needs them.
        failNextAllocation = true;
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

}  // namespace beast
