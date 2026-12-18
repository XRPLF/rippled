#include <xrpl/beast/clock/manual_clock.h>
#include <xrpl/beast/container/aged_container_utility.h>
#include <xrpl/beast/container/aged_map.h>
#include <xrpl/beast/container/aged_multimap.h>
#include <xrpl/beast/container/aged_multiset.h>
#include <xrpl/beast/container/aged_set.h>
#include <xrpl/beast/container/aged_unordered_map.h>
#include <xrpl/beast/container/aged_unordered_multimap.h>
#include <xrpl/beast/container/aged_unordered_multiset.h>
#include <xrpl/beast/container/aged_unordered_set.h>
#include <xrpl/beast/container/detail/aged_ordered_container.h>
#include <xrpl/beast/container/detail/aged_unordered_container.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace beast {

namespace {

using Key = std::string;
using Mapped = int;
using BaseClock = std::chrono::steady_clock;
using TestClock = ManualClock<BaseClock>;
using TimePoint = TestClock::time_point;

// A key that orders after each key of withInitList().
constexpr char const* kExtraKey = "zebra";
constexpr Mapped kExtraMapped = 26;

// Added to a mapped value to get a second value with the same key.
constexpr Mapped kMappedOffset = 100;

// More elements than a new unordered container has buckets.
constexpr std::size_t kGrowthCount = 1'000;

static_assert(std::is_same_v<AgedSet<Key>, detail::AgedOrderedContainer<false, false, Key, void>>);
static_assert(
    std::is_same_v<AgedMultiset<Key>, detail::AgedOrderedContainer<true, false, Key, void>>);
static_assert(
    std::is_same_v<AgedMap<Key, Mapped>, detail::AgedOrderedContainer<false, true, Key, Mapped>>);
static_assert(std::is_same_v<
              AgedMultimap<Key, Mapped>,
              detail::AgedOrderedContainer<true, true, Key, Mapped>>);
static_assert(
    std::is_same_v<AgedUnorderedSet<Key>, detail::AgedUnorderedContainer<false, false, Key, void>>);
static_assert(std::is_same_v<
              AgedUnorderedMultiset<Key>,
              detail::AgedUnorderedContainer<true, false, Key, void>>);
static_assert(std::is_same_v<
              AgedUnorderedMap<Key, Mapped>,
              detail::AgedUnorderedContainer<false, true, Key, Mapped>>);
static_assert(std::is_same_v<
              AgedUnorderedMultimap<Key, Mapped>,
              detail::AgedUnorderedContainer<true, true, Key, Mapped>>);

/**
 * A key comparison that has no default constructor.
 *
 * A container that default-constructs its comparison does not compile with this type.
 */
struct TestCompare
{
    explicit TestCompare(int)
    {
    }

    /**
     * Compare two keys.
     *
     * @param lhs The first key.
     * @param rhs The second key.
     * @return true if lhs orders before rhs.
     */
    bool
    operator()(Key const& lhs, Key const& rhs) const
    {
        return lhs < rhs;
    }
};

/**
 * A key hash that has no default constructor.
 *
 * A container that default-constructs its hash does not compile with this type.
 */
struct TestHash
{
    explicit TestHash(int)
    {
    }

    /**
     * Hash a key.
     *
     * @param key The key.
     * @return The hash of the key.
     */
    std::size_t
    operator()(Key const& key) const
    {
        return std::hash<Key>()(key);
    }
};

/**
 * A key equality that has no default constructor.
 *
 * A container that default-constructs its key equality does not compile with this type.
 */
struct TestEqual
{
    explicit TestEqual(int)
    {
    }

    /**
     * Compare two keys.
     *
     * @param lhs The first key.
     * @param rhs The second key.
     * @return true if the keys are equal.
     */
    bool
    operator()(Key const& lhs, Key const& rhs) const
    {
        return lhs == rhs;
    }
};

/**
 * An allocator that has no default constructor.
 *
 * A container that default-constructs its allocator does not compile with this type.
 *
 * @tparam T The type to allocate.
 */
template <class T>
struct TestAllocator
{
    // Required by std::allocator_traits.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using value_type = T;

    explicit TestAllocator(int)
    {
    }

    template <class U>
    TestAllocator(TestAllocator<U> const&) noexcept
    {
    }

    /**
     * Allocate storage.
     *
     * @param count The number of objects.
     * @return The storage.
     */
    T*
    allocate(std::size_t count)
    {
        return static_cast<T*>(::operator new(count * sizeof(T)));
    }

    /**
     * Free storage.
     *
     * @param pointer The storage.
     */
    void
    deallocate(T* pointer, std::size_t) noexcept
    {
        ::operator delete(static_cast<void*>(pointer));
    }

    template <class U>
    bool
    operator==(TestAllocator<U> const&) const noexcept
    {
        return true;
    }
};

/**
 * Change the letters of a key to lower case.
 *
 * @param key The key.
 * @return The key in lower case.
 */
Key
folded(Key key)
{
    std::ranges::transform(key, key.begin(), [](unsigned char letter) {
        return static_cast<char>(std::tolower(letter));
    });
    return key;
}

/**
 * A key hash that ignores the case of the letters.
 */
struct FoldedHash
{
    /**
     * Hash a key.
     *
     * @param key The key.
     * @return The hash of the key in lower case.
     */
    std::size_t
    operator()(Key const& key) const
    {
        return std::hash<Key>()(folded(key));
    }
};

/**
 * A key equality that ignores the case of the letters.
 */
struct FoldedEqual
{
    /**
     * Compare two keys.
     *
     * @param lhs The first key.
     * @param rhs The second key.
     * @return true if the keys are equal in lower case.
     */
    bool
    operator()(Key const& lhs, Key const& rhs) const
    {
        return folded(lhs) == folded(rhs);
    }
};

/**
 * The record of the storage that a set of TrackingAllocator objects gave out.
 */
struct TrackingLog
{
    // The identifier of the allocator of each block that is not freed.
    std::map<void const*, int> live;

    // The number of blocks that were freed through an allocator that did not allocate them.
    std::size_t mismatches = 0;
};

/**
 * An allocator with state. Two allocators are equal only if they have the same identifier.
 *
 * @tparam T The type to allocate.
 */
template <class T>
struct TrackingAllocator
{
    // Required by std::allocator_traits.
    // NOLINTBEGIN(readability-identifier-naming)
    using value_type = T;
    // A swap of two containers with unequal allocators is valid only if the allocators go along.
    using propagate_on_container_swap = std::true_type;
    // NOLINTEND(readability-identifier-naming)

    TrackingLog* log;
    int id;

    /**
     * @param log The record of the storage, which must exist for longer than the allocator.
     * @param id The identifier of the allocator.
     */
    TrackingAllocator(TrackingLog& log, int id) : log(&log), id(id)
    {
    }

    template <class U>
    TrackingAllocator(TrackingAllocator<U> const& other) noexcept : log(other.log), id(other.id)
    {
    }

    /**
     * Allocate storage and record it.
     *
     * @param count The number of objects.
     * @return The storage.
     */
    T*
    allocate(std::size_t count)
    {
        auto* const pointer = std::allocator<T>().allocate(count);
        log->live.emplace(pointer, id);
        return pointer;
    }

    /**
     * Free storage, and record a mismatch if an equal allocator did not allocate it.
     *
     * @param pointer The storage.
     * @param count The number of objects.
     */
    void
    deallocate(T* pointer, std::size_t count) noexcept
    {
        auto const block = log->live.find(static_cast<void const*>(pointer));
        if (block == log->live.end() || block->second != id)
            ++log->mismatches;
        if (block != log->live.end())
            log->live.erase(block);
        std::allocator<T>().deallocate(pointer, count);
    }

    template <class U>
    bool
    operator==(TrackingAllocator<U> const& other) const noexcept
    {
        return id == other.id;
    }
};

/**
 * A key with a constructor that throws on request.
 */
struct Fragile
{
    int id;

    /**
     * @param id The value of the key.
     * @param fail true to throw std::runtime_error.
     */
    Fragile(int id, bool fail) : id(id)
    {
        if (fail)
            throw std::runtime_error("Fragile");
    }

    auto
    operator<=>(Fragile const&) const = default;
};

/**
 * The hash of a Fragile key.
 */
struct FragileHash
{
    /**
     * Hash a key.
     *
     * @param key The key.
     * @return The hash of the key.
     */
    std::size_t
    operator()(Fragile const& key) const
    {
        return std::hash<int>()(key.id);
    }
};

/**
 * The value type of a container, with a key that is not const.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
using Value = std::conditional_t<Cont::IsMapType::value, std::pair<Key, Mapped>, Key>;

/**
 * A list of values of a container.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
using Values = std::vector<Value<Cont>>;

/**
 * The ordered container with the same kind of elements as another container.
 *
 * @tparam Cont The container type that gives the kind of elements.
 * @tparam Compare The key comparison.
 * @tparam Allocator The allocator.
 */
template <class Cont, class Compare = std::less<Key>, class Allocator = std::allocator<Value<Cont>>>
using Ordered = detail::AgedOrderedContainer<
    Cont::IsMultiType::value,
    Cont::IsMapType::value,
    Key,
    typename Cont::MappedType,
    BaseClock,
    Compare,
    Allocator>;

/**
 * The unordered container with the same kind of elements as another container.
 *
 * @tparam Cont The container type that gives the kind of elements.
 * @tparam Hash The key hash.
 * @tparam KeyEqual The key equality.
 * @tparam Allocator The allocator.
 */
template <
    class Cont,
    class Hash = std::hash<Key>,
    class KeyEqual = std::equal_to<Key>,
    class Allocator = std::allocator<Value<Cont>>>
using Unordered = detail::AgedUnorderedContainer<
    Cont::IsMultiType::value,
    Cont::IsMapType::value,
    Key,
    typename Cont::MappedType,
    BaseClock,
    Hash,
    KeyEqual,
    Allocator>;

/**
 * The value type of a container that has another key type.
 *
 * @tparam Cont The container type that gives the kind of elements.
 * @tparam NewKey The key type.
 */
template <class Cont, class NewKey>
using ValueFor =
    std::conditional_t<Cont::IsMapType::value, std::pair<NewKey const, Mapped>, NewKey>;

/**
 * The container of the same kind as another container, with another key type and allocator.
 *
 * @tparam Cont The container type that gives the kind of container.
 * @tparam NewKey The key type.
 * @tparam Hash The key hash, which only an unordered container uses.
 * @tparam Allocator The allocator.
 */
template <class Cont, class NewKey, class Hash, class Allocator>
using Rebuilt = std::conditional_t<
    Cont::IsUnorderedType::value,
    detail::AgedUnorderedContainer<
        Cont::IsMultiType::value,
        Cont::IsMapType::value,
        NewKey,
        typename Cont::MappedType,
        BaseClock,
        Hash,
        std::equal_to<NewKey>,
        Allocator>,
    detail::AgedOrderedContainer<
        Cont::IsMultiType::value,
        Cont::IsMapType::value,
        NewKey,
        typename Cont::MappedType,
        BaseClock,
        std::less<NewKey>,
        Allocator>>;

/**
 * The keys of a container in the order of their age, each with its time.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
using Ages = std::vector<std::pair<typename Cont::KeyType, TimePoint>>;

/**
 * Call a function with the list of the elements that the tests put in a container, in the order
 * of their keys.
 *
 * @tparam Cont The container type.
 * @tparam Use The type of the function.
 * @param use The function. Its argument is the list, which is valid only during the call.
 */
template <class Cont, class Use>
void
withInitList(Use const& use)
{
    // The storage of a std::initializer_list lives as long as the local object that it initializes.
    if constexpr (Cont::IsMapType::value)
    {
        std::initializer_list<typename Cont::ValueType> const list{
            {"apple", 1},
            {"banana", 2},
            {"cherry", 3},
            {"grape", 4},
            {"orange", 5},
        };
        use(list);
    }
    else
    {
        std::initializer_list<typename Cont::ValueType> const list{
            "apple",
            "banana",
            "cherry",
            "grape",
            "orange",
        };
        use(list);
    }
}

/**
 * Get the key of a set value.
 *
 * @tparam V The value type.
 * @param value The value.
 * @return The key.
 */
template <class V>
V
keyOf(V const& value)
{
    return value;
}

/**
 * Get the key of a map value.
 *
 * @tparam First The key type of the pair, which can be const.
 * @tparam Second The mapped type.
 * @param value The value.
 * @return The key.
 */
template <class First, class Second>
std::remove_const_t<First>
keyOf(std::pair<First, Second> const& value)
{
    return value.first;
}

/**
 * Make a value of a container.
 *
 * @tparam Cont The container type.
 * @param key The key.
 * @param mapped The mapped value, which only a map type uses.
 * @return The value.
 */
template <class Cont>
Value<Cont>
makeValue(Key key, Mapped mapped)
{
    if constexpr (Cont::IsMapType::value)
    {
        return {std::move(key), mapped};
    }
    else
    {
        return key;
    }
}

/**
 * Get the elements of withInitList() as a list of values.
 *
 * @tparam Cont The container type.
 * @return The values, in the order of their keys.
 */
template <class Cont>
Values<Cont>
initValues()
{
    Values<Cont> values;
    withInitList<Cont>([&values](auto const& list) { values.assign(list.begin(), list.end()); });
    return values;
}

/**
 * Make a second value with the key of a value. For a map type the mapped value is different.
 *
 * @tparam Cont The container type.
 * @param value The value.
 * @return The second value.
 */
template <class Cont>
Value<Cont>
withOtherMapped(Value<Cont> value)
{
    if constexpr (Cont::IsMapType::value)
        value.second += kMappedOffset;
    return value;
}

/**
 * Make one of a sequence of keys that withInitList() does not have.
 *
 * @param index The position in the sequence.
 * @return The key.
 */
Key
numberedKey(std::size_t index)
{
    return "key" + std::to_string(index);
}

/**
 * Get the keys of a range of values.
 *
 * @tparam Range The range type.
 * @param range The values.
 * @return The keys, in the order of the range.
 */
template <class Range>
std::vector<Key>
keysOf(Range const& range)
{
    std::vector<Key> keys;
    std::transform(range.begin(), range.end(), std::back_inserter(keys), [](auto const& value) {
        return keyOf(value);
    });
    return keys;
}

/**
 * Get a list of keys in the opposite order.
 *
 * @param keys The keys.
 * @return The keys, last first.
 */
std::vector<Key>
reversed(std::vector<Key> keys)
{
    std::ranges::reverse(keys);
    return keys;
}

/**
 * Get the key and the time of each element, oldest first.
 *
 * @tparam Cont The container type.
 * @param c The container.
 * @return The keys and times.
 */
template <class Cont>
Ages<Cont>
agesOf(Cont const& c)
{
    Ages<Cont> ages;
    for (auto iter = c.chronological.cbegin(); iter != c.chronological.cend(); ++iter)
        ages.emplace_back(keyOf(*iter), iter.when());
    return ages;
}

/**
 * Check the order of the elements by age, in both directions, and that no element is older
 * than the element before it.
 *
 * @tparam Cont The container type.
 * @param c The container.
 * @param expected The keys, oldest first.
 */
template <class Cont>
void
expectAgeOrder(Cont const& c, std::vector<Key> const& expected)
{
    auto const& chronological = c.chronological;
    EXPECT_EQ(keysOf(chronological), expected);

    std::vector<Key> backward;
    for (auto iter = chronological.crbegin(); iter != chronological.crend(); ++iter)
        backward.push_back(keyOf(*iter));
    EXPECT_EQ(backward, reversed(expected));

    EXPECT_TRUE(std::ranges::is_sorted(agesOf(c), {}, [](auto const& age) { return age.second; }));
}

/**
 * Check that each element of a container has the same time.
 *
 * @tparam Cont The container type.
 * @param c The container.
 * @param time The expected time.
 */
template <class Cont>
void
expectEachTime(Cont const& c, TimePoint time)
{
    for (auto const& age : agesOf(c))
        EXPECT_EQ(age.second, time) << age.first;
}

/**
 * Check that each element of an unordered container is in the bucket of its key, and that the
 * buckets together have each element one time.
 *
 * @tparam Cont The container type, which can be const.
 * @param c The container.
 */
template <class Cont>
void
expectBuckets(Cont& c)
{
    auto total = 0uz;
    for (auto i = 0uz; i < c.bucketCount(); ++i)
    {
        auto count = 0uz;
        auto const last = c.end(i);
        for (auto iter = c.begin(i); iter != last; ++iter)
        {
            EXPECT_EQ(c.bucket(keyOf(*iter)), i) << keyOf(*iter);
            ++count;
        }
        EXPECT_EQ(c.bucketSize(i), count) << i;
        EXPECT_EQ(static_cast<std::size_t>(std::distance(c.cbegin(i), c.cend(i))), count) << i;
        total += count;
    }
    EXPECT_EQ(total, c.size());
}

/**
 * Check the elements of a container and the size of each of its iterator ranges. An ordered
 * container must give the elements in the order of the keys, and equal keys in the order of
 * their insertion.
 *
 * @tparam Cont The container type, which can be const.
 * @tparam ExpectedValues The type of the list of expected values.
 * @param c The container.
 * @param expected The expected values, in the order of their insertion.
 */
template <class Cont, class ExpectedValues>
void
expectRanges(Cont& c, ExpectedValues const& expected)
{
    ASSERT_EQ(c.size(), expected.size());
    EXPECT_EQ(c.empty(), expected.empty());

    Values<Cont> const forward(c.begin(), c.end());
    Values<Cont> wanted(expected.begin(), expected.end());
    if constexpr (Cont::IsUnorderedType::value)
    {
        // An unordered container gives no iteration order.
        auto actual = forward;
        std::ranges::sort(actual);
        std::ranges::sort(wanted);
        EXPECT_EQ(actual, wanted);
        ASSERT_NO_FATAL_FAILURE(expectBuckets(c));
    }
    else
    {
        std::ranges::stable_sort(wanted, {}, [](auto const& value) { return keyOf(value); });
        EXPECT_EQ(forward, wanted);
        EXPECT_EQ(Values<Cont>(c.cbegin(), c.cend()), wanted);

        std::ranges::reverse(wanted);
        EXPECT_EQ(Values<Cont>(c.rbegin(), c.rend()), wanted);
        EXPECT_EQ(Values<Cont>(c.crbegin(), c.crend()), wanted);
    }

    auto const count = static_cast<std::ptrdiff_t>(expected.size());
    EXPECT_EQ(std::distance(c.cbegin(), c.cend()), count);
    EXPECT_EQ(std::distance(c.chronological.begin(), c.chronological.end()), count);
    EXPECT_EQ(std::distance(c.chronological.cbegin(), c.chronological.cend()), count);
    EXPECT_EQ(std::distance(c.chronological.rbegin(), c.chronological.rend()), count);
    EXPECT_EQ(std::distance(c.chronological.crbegin(), c.chronological.crend()), count);
}

/**
 * Check that a container has the expected values. The checks are those of expectRanges() for
 * the container and for a const reference to it. A map with unique keys must also give each
 * expected value through at() and operator[].
 *
 * @tparam Cont The container type.
 * @tparam ExpectedValues The type of the list of expected values.
 * @param c The container.
 * @param expected The expected values, in the order of their insertion.
 */
template <class Cont, class ExpectedValues>
void
expectContents(Cont& c, ExpectedValues const& expected)
{
    ASSERT_NO_FATAL_FAILURE(expectRanges(c, expected));
    ASSERT_NO_FATAL_FAILURE(expectRanges(std::as_const(c), expected));

    if constexpr (Cont::IsMapType::value && !Cont::IsMultiType::value)
    {
        // A missing key must fail here, because operator[] inserts it.
        for (auto const& value : expected)
            ASSERT_NO_THROW(static_cast<void>(c.at(value.first))) << value.first;
        for (auto const& value : expected)
            EXPECT_EQ(c[value.first], value.second) << value.first;
    }
}

/**
 * Construct a container and check its contents.
 *
 * @tparam C The container type.
 * @tparam Args The types of the constructor arguments.
 * @param arguments The names of the constructor arguments after the clock, for a failure.
 * @param expected The values that the container must have.
 * @param args The constructor arguments.
 */
template <class C, class... Args>
void
expectConstructed(char const* arguments, Values<C> const& expected, Args&&... args)
{
    SCOPED_TRACE(arguments);
    C c(std::forward<Args>(args)...);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
}

/**
 * Construct a container with each combination of the custom function objects and a custom
 * allocator, and check the contents of each. The function objects are a comparison for an
 * ordered container, and a hash and a key equality for an unordered container.
 *
 * @tparam Cont The container type that gives the kind of container.
 * @tparam Source The types of the constructor arguments that come before the clock.
 * @param clock The clock of the containers.
 * @param expected The values that each container must have.
 * @param source The constructor arguments that come before the clock.
 */
template <class Cont, class... Source>
void
expectConstructors(TestClock& clock, Values<Cont> const& expected, Source const&... source)
{
    using Allocator = std::allocator<Value<Cont>>;
    using MyAllocator = TestAllocator<Value<Cont>>;

    if constexpr (Cont::IsUnorderedType::value)
    {
        using Hash = std::hash<Key>;
        using Equal = std::equal_to<Key>;

        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, Hash, Equal, Allocator>>(
            "none", expected, source..., clock)));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, TestHash, Equal, Allocator>>(
            "hash", expected, source..., clock, TestHash(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, Hash, TestEqual, Allocator>>(
            "key equality", expected, source..., clock, TestEqual(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, Hash, Equal, MyAllocator>>(
            "allocator", expected, source..., clock, MyAllocator(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, TestHash, TestEqual, Allocator>>(
            "hash, key equality", expected, source..., clock, TestHash(1), TestEqual(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, TestHash, Equal, MyAllocator>>(
            "hash, allocator", expected, source..., clock, TestHash(1), MyAllocator(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Unordered<Cont, Hash, TestEqual, MyAllocator>>(
            "key equality, allocator", expected, source..., clock, TestEqual(1), MyAllocator(1))));
        ASSERT_NO_FATAL_FAILURE(
            (expectConstructed<Unordered<Cont, TestHash, TestEqual, MyAllocator>>(
                "hash, key equality, allocator",
                expected,
                source...,
                clock,
                TestHash(1),
                TestEqual(1),
                MyAllocator(1))));
    }
    else
    {
        using Compare = std::less<Key>;

        ASSERT_NO_FATAL_FAILURE((expectConstructed<Ordered<Cont, Compare, Allocator>>(
            "none", expected, source..., clock)));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Ordered<Cont, TestCompare, Allocator>>(
            "comparison", expected, source..., clock, TestCompare(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Ordered<Cont, Compare, MyAllocator>>(
            "allocator", expected, source..., clock, MyAllocator(1))));
        ASSERT_NO_FATAL_FAILURE((expectConstructed<Ordered<Cont, TestCompare, MyAllocator>>(
            "comparison, allocator", expected, source..., clock, TestCompare(1), MyAllocator(1))));
    }
}

/**
 * Fill a container in the reverse order of the keys, with a later time for each element.
 *
 * @tparam Cont The container type.
 * @param c The container, which must be empty.
 * @param clock The clock of the container.
 * @param values The values to insert.
 */
template <class Cont>
void
fillInReverseKeyOrder(Cont& c, TestClock& clock, Values<Cont> values)
{
    // The age order is the reverse of the key order, so that a test cannot take one for the other.
    std::ranges::sort(values);
    std::ranges::reverse(values);
    for (auto const& value : values)
    {
        ++clock;
        c.insert(value);
    }
}

/**
 * Insert values into a container as fillInReverseKeyOrder() does, then advance the clock, so
 * that a change of a time to the present shows on each element.
 *
 * @tparam Cont The container type.
 * @param c The container, which must be empty.
 * @param clock The clock of the container.
 * @param values The values to insert.
 */
template <class Cont>
void
fillInThePast(Cont& c, TestClock& clock, Values<Cont> const& values)
{
    fillInReverseKeyOrder(c, clock, values);
    ++clock;
}

/**
 * Get the iterator to the last element of a range. A forward walk finds it, because the
 * iterators of an unordered container cannot go back.
 *
 * @tparam Iter The iterator type.
 * @param first The start of the range.
 * @param last The end of the range, which must not be equal to first.
 * @return The iterator one before last.
 */
template <class Iter>
Iter
lastBefore(Iter first, Iter const last)
{
    auto result = first;
    while (++first != last)
        result = first;
    return result;
}

/**
 * Check that the elements of a container are a part of a list of ages, with no change to the
 * order or to a time.
 *
 * @tparam Cont The container type.
 * @param c The container, which has each element of a key or none of them.
 * @param ages The ages before elements were erased.
 */
template <class Cont>
void
expectAgesKept(Cont const& c, Ages<Cont> ages)
{
    std::erase_if(ages, [&c](auto const& age) { return c.count(age.first) == 0; });
    EXPECT_EQ(agesOf(c), ages);
}

/**
 * Erase the elements of a range one at a time, and check the result of each erase.
 *
 * An erase invalidates only the iterators to the erased element, so last stays valid.
 *
 * @tparam Cont The container type.
 * @tparam Iter The iterator type, of the container or of its chronological member.
 * @param c The container, which must not have equal keys.
 * @param first The start of the range to erase.
 * @param last The end of the range to erase.
 */
template <class Cont, class Iter>
void
expectEraseEach(Cont& c, Iter first, Iter const last)
{
    auto const ages = agesOf(c);
    auto size = c.size();
    while (first != last)
    {
        auto const key = keyOf(*first);
        auto const next = std::next(first);
        first = c.erase(first);
        ASSERT_TRUE(first == next);
        ASSERT_EQ(c.size(), --size);
        ASSERT_EQ(c.count(key), 0u) << key;
        ASSERT_NO_FATAL_FAILURE(expectAgesKept(c, ages));
        if (c.empty())
        {
            ASSERT_TRUE(first == last);
        }
    }
}

/**
 * Erase all elements of a container except the first and the last of an iterator source, and
 * check what stays.
 *
 * @tparam Cont The container type.
 * @tparam Source The type of the iterator source.
 * @param c The container, which must have more than 2 elements and no equal keys.
 * @param source The container or its chronological member, which gives begin() and end().
 */
template <class Cont, class Source>
void
expectEraseMiddle(Cont& c, Source const& source)
{
    ASSERT_GT(c.size(), 2u);
    ASSERT_EQ(std::distance(source.begin(), source.end()), static_cast<std::ptrdiff_t>(c.size()));
    auto const ages = agesOf(c);
    auto const front = *source.begin();
    auto const second = std::next(source.begin());
    auto const back = lastBefore(second, source.end());
    auto const backValue = *back;

    auto const result = c.erase(second, back);

    ASSERT_EQ(c.size(), 2u);
    ASSERT_EQ(std::distance(source.begin(), source.end()), 2);
    EXPECT_EQ(front, *source.begin());
    EXPECT_EQ(backValue, *std::next(source.begin()));
    EXPECT_TRUE(result == std::next(source.begin()));
    EXPECT_EQ(c.count(keyOf(front)), 1u);
    EXPECT_EQ(c.count(keyOf(backValue)), 1u);
    ASSERT_NO_FATAL_FAILURE(expectAgesKept(c, ages));
}

/**
 * Get the position that an insert function of a container with unique keys returned.
 *
 * @tparam Iter The iterator type.
 * @param result The result of the insert function.
 * @return The iterator to the new element, or to the element that has the key.
 */
template <class Iter>
Iter
positionOf(std::pair<Iter, bool> const& result)
{
    return result.first;
}

/**
 * Get the position that an insert function returned.
 *
 * @tparam Iter The iterator type.
 * @param result The result of the insert function.
 * @return The iterator to the new element, or to the element that has the key.
 */
template <class Iter>
Iter
positionOf(Iter const& result)
{
    return result;
}

/**
 * Check the flag that an insert function of a container with unique keys returned.
 *
 * @tparam Iter The iterator type.
 * @param result The result of the insert function.
 * @param inserted The expected flag.
 */
template <class Iter>
void
expectInsertedFlag(std::pair<Iter, bool> const& result, bool inserted)
{
    EXPECT_EQ(result.second, inserted);
}

/**
 * Accept the result of an insert function that returns no flag.
 *
 * @tparam Iter The iterator type.
 */
template <class Iter>
void
expectInsertedFlag(Iter const&, bool)
{
}

/**
 * Check that the source of a move is empty, and that lookup, insertion, copy and assignment
 * work on it.
 *
 * @tparam Cont The container type.
 * @param c The source of the move.
 * @param clock The clock of the source.
 * @param values Values with unique keys, which the function puts in the source.
 */
template <class Cont>
void
expectEmptyAndUsable(Cont& c, TestClock& clock, Values<Cont> const& values)
{
    ASSERT_FALSE(values.empty());
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<Cont>{}));
    EXPECT_TRUE(c.begin() == c.end());
    EXPECT_TRUE(c.chronological.begin() == c.chronological.end());
    EXPECT_EQ(&c.clock(), &clock);
    for (auto const& value : values)
    {
        auto const key = keyOf(value);
        EXPECT_EQ(c.count(key), 0u) << key;
        EXPECT_TRUE(c.find(key) == c.end()) << key;
        EXPECT_TRUE(c.equalRange(key).first == c.end()) << key;
    }
    EXPECT_TRUE(c == Cont(clock));

    Cont copy(c);
    ASSERT_NO_FATAL_FAILURE(expectContents(copy, Values<Cont>{}));

    ++clock;
    auto const position = positionOf(c.insert(values.front()));
    ASSERT_TRUE(position != c.end());
    EXPECT_EQ(position.when(), clock.now());
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<Cont>{values.front()}));

    Cont const filled(values.begin(), values.end(), clock);
    c = filled;
    ASSERT_NO_FATAL_FAILURE(expectContents(c, values));

    c = std::move(copy);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<Cont>{}));

    for (auto i = 0uz; i < kGrowthCount; ++i)
        c.insert(makeValue<Cont>(numberedKey(i), static_cast<Mapped>(i)));
    EXPECT_EQ(c.size(), kGrowthCount);
    for (auto i = 0uz; i < kGrowthCount; ++i)
        ASSERT_EQ(c.count(numberedKey(i)), 1u) << i;
}

/**
 * Call a function for each member function that inserts one value.
 *
 * @tparam Cont The container type.
 * @tparam Check The type of the function.
 * @param check The function. The arguments are the name of the member function, and a function
 *        that inserts a value into a container and returns the result of the member function.
 */
template <class Cont, class Check>
void
forEachInsertForm(Check const& check)
{
    using ValueType = Cont::ValueType;

    check("insert(value const&)", [](Cont& c, Value<Cont> const& value) {
        ValueType const exact(value);
        return c.insert(exact);
    });
    check("insert(value&&)", [](Cont& c, Value<Cont> const& value) {
        return c.insert(ValueType(value));
    });
    check("insert(convertible)", [](Cont& c, Value<Cont> const& value) { return c.insert(value); });
    check("insert(hint, value const&)", [](Cont& c, Value<Cont> const& value) {
        ValueType const exact(value);
        return c.insert(c.cend(), exact);
    });
    check("insert(hint, value&&)", [](Cont& c, Value<Cont> const& value) {
        return c.insert(c.cend(), ValueType(value));
    });
    check("insert(hint, convertible)", [](Cont& c, Value<Cont> const& value) {
        return c.insert(c.cend(), value);
    });
    // Only a map type has a value type with a key that is not const.
    if constexpr (Cont::IsMapType::value)
    {
        check("insert(convertible&&)", [](Cont& c, Value<Cont> const& value) {
            return c.insert(Value<Cont>(value));
        });
        check("insert(hint, convertible&&)", [](Cont& c, Value<Cont> const& value) {
            return c.insert(c.cend(), Value<Cont>(value));
        });
    }
    check("emplace", [](Cont& c, Value<Cont> const& value) { return c.emplace(value); });
    check("emplaceHint", [](Cont& c, Value<Cont> const& value) {
        return c.emplaceHint(c.cend(), value);
    });
}

/**
 * Construct an element with a Fragile key in place.
 *
 * @tparam Cont The container type.
 * @param c The container.
 * @param id The value of the key.
 * @param fail true to make the constructor of the key throw.
 * @param hint true to use emplaceHint(), false to use emplace().
 */
template <class Cont>
void
emplaceFragile(Cont& c, int id, bool fail, bool hint)
{
    if constexpr (Cont::IsMapType::value)
    {
        auto const key = std::make_tuple(id, fail);
        auto const mapped = std::make_tuple(0);
        if (hint)
        {
            c.emplaceHint(c.cend(), std::piecewise_construct, key, mapped);
        }
        else
        {
            c.emplace(std::piecewise_construct, key, mapped);
        }
    }
    else
    {
        if (hint)
        {
            c.emplaceHint(c.cend(), id, fail);
        }
        else
        {
            c.emplace(id, fail);
        }
    }
}

/**
 * Gives the name of a container type to gtest.
 */
struct ContainerNames
{
    /**
     * Get the name of a container type.
     *
     * @tparam Cont The container type.
     * @return The name of the alias template of the container.
     */
    template <class Cont>
    static std::string
    // NOLINTNEXTLINE(readability-identifier-naming) - required by gtest
    GetName(int)
    {
        std::string name = "Aged";
        if (Cont::IsUnorderedType::value)
            name += "Unordered";
        if (Cont::IsMultiType::value)
        {
            name += Cont::IsMapType::value ? "Multimap" : "Multiset";
        }
        else
        {
            name += Cont::IsMapType::value ? "Map" : "Set";
        }
        return name;
    }
};

using OrderedTypes = ::testing::
    Types<AgedSet<Key>, AgedMap<Key, Mapped>, AgedMultiset<Key>, AgedMultimap<Key, Mapped>>;

using UnorderedTypes = ::testing::Types<
    AgedUnorderedSet<Key>,
    AgedUnorderedMap<Key, Mapped>,
    AgedUnorderedMultiset<Key>,
    AgedUnorderedMultimap<Key, Mapped>>;

using AllTypes = ::testing::Types<
    AgedSet<Key>,
    AgedMap<Key, Mapped>,
    AgedMultiset<Key>,
    AgedMultimap<Key, Mapped>,
    AgedUnorderedSet<Key>,
    AgedUnorderedMap<Key, Mapped>,
    AgedUnorderedMultiset<Key>,
    AgedUnorderedMultimap<Key, Mapped>>;

using UniqueTypes = ::testing::
    Types<AgedSet<Key>, AgedMap<Key, Mapped>, AgedUnorderedSet<Key>, AgedUnorderedMap<Key, Mapped>>;

using MultiTypes = ::testing::Types<
    AgedMultiset<Key>,
    AgedMultimap<Key, Mapped>,
    AgedUnorderedMultiset<Key>,
    AgedUnorderedMultimap<Key, Mapped>>;

using UniqueMapTypes = ::testing::Types<AgedMap<Key, Mapped>, AgedUnorderedMap<Key, Mapped>>;

}  // namespace

/**
 * Tests that apply to each aged container type.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedAssociativeContainer : ::testing::Test
{
    TestClock clock;
    Values<Cont> const values = initValues<Cont>();
    Value<Cont> const extra = makeValue<Cont>(kExtraKey, kExtraMapped);
};

/**
 * Tests that apply only to the ordered aged container types.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedOrderedAssociativeContainer : AgedAssociativeContainer<Cont>
{
};

/**
 * Tests that apply only to the unordered aged container types.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedUnorderedAssociativeContainer : AgedAssociativeContainer<Cont>
{
};

/**
 * Tests that apply only to the aged container types with unique keys.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedUniqueContainer : AgedAssociativeContainer<Cont>
{
};

/**
 * Tests that apply only to the aged container types that can have equal keys.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedMultiContainer : AgedAssociativeContainer<Cont>
{
};

/**
 * Tests that apply only to the aged map types with unique keys.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
struct AgedUniqueMapContainer : AgedAssociativeContainer<Cont>
{
};

TYPED_TEST_SUITE(AgedAssociativeContainer, AllTypes, ContainerNames);
TYPED_TEST_SUITE(AgedOrderedAssociativeContainer, OrderedTypes, ContainerNames);
TYPED_TEST_SUITE(AgedUnorderedAssociativeContainer, UnorderedTypes, ContainerNames);
TYPED_TEST_SUITE(AgedUniqueContainer, UniqueTypes, ContainerNames);
TYPED_TEST_SUITE(AgedMultiContainer, MultiTypes, ContainerNames);
TYPED_TEST_SUITE(AgedUniqueMapContainer, UniqueMapTypes, ContainerNames);

TYPED_TEST(AgedAssociativeContainer, constructs_empty)
{
    ASSERT_NO_FATAL_FAILURE(expectConstructors<TypeParam>(this->clock, Values<TypeParam>{}));

    TypeParam const c(this->clock);
    EXPECT_TRUE(c.begin() == c.end());
    EXPECT_TRUE(c.chronological.begin() == c.chronological.end());
    EXPECT_GT(c.maxSize(), 0u);
}

TYPED_TEST(AgedAssociativeContainer, constructs_from_a_range)
{
    auto const& v = this->values;
    ASSERT_NO_FATAL_FAILURE(expectConstructors<TypeParam>(this->clock, v, v.begin(), v.end()));

    TypeParam const c(v.rbegin(), v.rend(), this->clock);
    ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keysOf(v))));
}

TYPED_TEST(AgedAssociativeContainer, constructs_from_an_initializer_list)
{
    withInitList<TypeParam>([this](auto const& list) {
        auto const& v = this->values;
        ASSERT_NO_FATAL_FAILURE(expectConstructors<TypeParam>(this->clock, v, list));

        TypeParam const c(list, this->clock);
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, keysOf(v)));
    });
}

TYPED_TEST(AgedOrderedAssociativeContainer, iterates_in_the_order_of_the_keys)
{
    auto const keys = keysOf(this->values);
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, this->values);

    EXPECT_EQ(keysOf(c), keys);
    EXPECT_EQ(keysOf(std::as_const(c)), keys);

    std::vector<Key> backward;
    for (auto iter = c.rbegin(); iter != c.rend(); ++iter)
        backward.push_back(keyOf(*iter));
    EXPECT_EQ(backward, reversed(keys));

    backward.clear();
    for (auto iter = c.end(); iter != c.begin();)
        backward.push_back(keyOf(*--iter));
    EXPECT_EQ(backward, reversed(keys));

    ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keys)));
}

TYPED_TEST(AgedOrderedAssociativeContainer, uses_the_given_comparison)
{
    auto const& v = this->values;
    Ordered<TypeParam, std::greater<Key>> const c(
        v.begin(), v.end(), this->clock, std::greater<Key>());

    EXPECT_EQ(keysOf(c), reversed(keysOf(v)));
    EXPECT_TRUE(c.keyComp()(keyOf(v[1]), keyOf(v[0])));
    for (auto const& value : v)
        EXPECT_EQ(c.count(keyOf(value)), 1u) << keyOf(value);
}

TYPED_TEST(AgedUnorderedAssociativeContainer, uses_the_given_hash_and_key_equality)
{
    auto const& v = this->values;
    Unordered<TypeParam, FoldedHash, FoldedEqual> c(
        v.begin(), v.end(), this->clock, FoldedHash(), FoldedEqual());

    for (auto const& value : v)
    {
        auto upper = keyOf(value);
        std::ranges::transform(upper, upper.begin(), [](unsigned char letter) {
            return static_cast<char>(std::toupper(letter));
        });
        ASSERT_NE(upper, keyOf(value));

        auto const found = c.find(upper);
        ASSERT_TRUE(found != c.end()) << upper;
        EXPECT_EQ(keyOf(*found), keyOf(value));
        EXPECT_EQ(c.count(upper), 1u) << upper;

        // Only a container with equal keys takes a key that differs in the case alone.
        c.insert(makeValue<TypeParam>(upper, kExtraMapped));
        EXPECT_EQ(c.count(upper), TypeParam::IsMultiType::value ? 2u : 1u) << upper;
    }
    ASSERT_NO_FATAL_FAILURE(expectBuckets(c));
}

TYPED_TEST(AgedOrderedAssociativeContainer, std_swap_exchanges_the_elements)
{
    auto const& v = this->values;
    TypeParam c1(v.begin(), v.end(), this->clock);
    TypeParam c2(this->clock);
    c2.insert(this->extra);

    std::swap(c1, c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c1, Values<TypeParam>{this->extra}));
    ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
}

TYPED_TEST(AgedAssociativeContainer, swap_exchanges_the_elements_the_ages_and_the_clocks)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    Values<TypeParam> const other{this->extra};

    TestClock otherClock;
    otherClock.advance(1h);
    TypeParam c1(this->clock);
    fillInReverseKeyOrder(c1, this->clock, v);
    TypeParam c2(otherClock);
    c2.insert(this->extra);

    auto const ages1 = agesOf(c1);
    auto const ages2 = agesOf(c2);
    auto const held = c1.find(keyOf(v[0]));
    ASSERT_TRUE(held != c1.end());
    auto const* const address = &*held;

    c1.swap(c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c1, other));
    ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
    EXPECT_EQ(agesOf(c1), ages2);
    EXPECT_EQ(agesOf(c2), ages1);
    EXPECT_EQ(&c1.clock(), &otherClock);
    EXPECT_EQ(&c2.clock(), &this->clock);
    ASSERT_TRUE(c2.find(keyOf(v[0])) == held);
    EXPECT_EQ(&*c2.find(keyOf(v[0])), address);

    beast::swap(c1, c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c1, v));
    ASSERT_NO_FATAL_FAILURE(expectContents(c2, other));
    EXPECT_EQ(agesOf(c1), ages1);
    EXPECT_EQ(agesOf(c2), ages2);
    EXPECT_EQ(&c1.clock(), &this->clock);
    EXPECT_EQ(&c2.clock(), &otherClock);

    // A new element gets its time from the clock that the container has after the swaps.
    auto const added = positionOf(c2.insert(makeValue<TypeParam>(numberedKey(0), kExtraMapped)));
    ASSERT_TRUE(added != c2.end());
    EXPECT_EQ(added.when(), otherClock.now());
}

TYPED_TEST(AgedAssociativeContainer, swap_without_a_namespace_keeps_the_times)
{
    auto const& v = this->values;
    TypeParam c1(this->clock);
    fillInReverseKeyOrder(c1, this->clock, v);
    TypeParam c2(this->clock);
    c2.insert(this->extra);
    auto const ages1 = agesOf(c1);
    auto const ages2 = agesOf(c2);
    ++this->clock;

    // This call uses only the swap that the argument types give. A swap through a move
    // construction and two move assignments gives each element the time of the clock.
    std::ranges::swap(c1, c2);

    EXPECT_EQ(agesOf(c1), ages2);
    EXPECT_EQ(agesOf(c2), ages1);
    static_assert(std::is_nothrow_swappable_v<TypeParam>);
}

TYPED_TEST(AgedAssociativeContainer, copy_gives_an_equal_container_with_new_times)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto const ages = agesOf(c);
    this->clock.advance(10s);

    auto const expectCopy = [&](TypeParam& copy) {
        ASSERT_NO_FATAL_FAILURE(expectContents(copy, v));
        EXPECT_TRUE(c == copy);
        EXPECT_FALSE(c != copy);
        expectEachTime(copy, this->clock.now());
        EXPECT_EQ(&copy.clock(), &this->clock);
    };

    {
        SCOPED_TRACE("copy construction");
        TypeParam copy(c);
        ASSERT_NO_FATAL_FAILURE(expectCopy(copy));
    }
    {
        SCOPED_TRACE("copy construction with an allocator");
        TypeParam copy(c, typename TypeParam::AllocatorType());
        ASSERT_NO_FATAL_FAILURE(expectCopy(copy));
    }
    {
        SCOPED_TRACE("copy assignment");
        TestClock otherClock;
        TypeParam copy(otherClock);
        copy.insert(this->extra);
        copy = c;
        ASSERT_NO_FATAL_FAILURE(expectCopy(copy));
    }

    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    EXPECT_EQ(agesOf(c), ages);
}

TYPED_TEST(AgedAssociativeContainer, copy_assignment_to_itself_changes_nothing)
{
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto const ages = agesOf(c);
    ++this->clock;

    auto const& alias = c;
    c = alias;

    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    EXPECT_EQ(agesOf(c), ages);
}

TYPED_TEST(AgedAssociativeContainer, assignment_of_an_initializer_list_replaces_the_elements)
{
    auto const& v = this->values;
    TypeParam c(this->clock);
    c.insert(this->extra);
    ++this->clock;

    withInitList<TypeParam>([&c](auto const& list) { c = list; });

    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, keysOf(v)));
    expectEachTime(c, this->clock.now());
    EXPECT_EQ(&c.clock(), &this->clock);
}

TYPED_TEST(AgedAssociativeContainer, move_construction_keeps_the_elements_and_their_times)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    auto const key = keyOf(v[0]);
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto const ages = agesOf(c);
    auto const held = c.find(key);
    ASSERT_TRUE(held != c.end());
    auto const* const address = &*held;
    this->clock.advance(10s);

    TypeParam moved(std::move(c));

    ASSERT_NO_FATAL_FAILURE(expectContents(moved, v));
    EXPECT_EQ(agesOf(moved), ages);
    EXPECT_EQ(&moved.clock(), &this->clock);
    ASSERT_TRUE(moved.find(key) == held);
    EXPECT_EQ(&*moved.find(key), address);
}

TYPED_TEST(AgedAssociativeContainer, move_construction_leaves_an_empty_usable_source)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);

    TypeParam moved(std::move(c));

    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectEmptyAndUsable(c, this->clock, v));
    ASSERT_NO_FATAL_FAILURE(expectContents(moved, v));
}

TYPED_TEST(AgedAssociativeContainer, move_construction_with_an_allocator_copies_the_elements)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    this->clock.advance(10s);

    TypeParam moved(std::move(c), typename TypeParam::AllocatorType());

    ASSERT_NO_FATAL_FAILURE(expectContents(moved, v));
    expectEachTime(moved, this->clock.now());
    EXPECT_EQ(&moved.clock(), &this->clock);

    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectEmptyAndUsable(c, this->clock, v));
    ASSERT_NO_FATAL_FAILURE(expectContents(moved, v));
}

TYPED_TEST(AgedAssociativeContainer, move_assignment_copies_the_elements_and_empties_the_source)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    this->clock.advance(10s);

    TestClock otherClock;
    TypeParam target(otherClock);
    target.insert(this->extra);

    target = std::move(c);

    ASSERT_NO_FATAL_FAILURE(expectContents(target, v));
    expectEachTime(target, this->clock.now());
    EXPECT_EQ(&target.clock(), &this->clock);

    // NOLINTNEXTLINE(bugprone-use-after-move)
    ASSERT_NO_FATAL_FAILURE(expectEmptyAndUsable(c, this->clock, v));
    ASSERT_NO_FATAL_FAILURE(expectContents(target, v));
}

TYPED_TEST(AgedAssociativeContainer, iterator_converts_to_const_iterator)
{
    using Iterator = TypeParam::Iterator;
    using ConstIterator = TypeParam::ConstIterator;

    // The iterator of a set type is the const iterator.
    static_assert(
        std::is_same_v<Iterator, ConstIterator> ||
        !std::is_constructible_v<Iterator, ConstIterator>);
    static_assert(
        std::is_same_v<Iterator, ConstIterator> || !std::is_assignable_v<Iterator&, ConstIterator>);

    auto const& v = this->values;
    auto const key = keyOf(v[2]);
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);

    Iterator const iter{c.find(key)};
    ASSERT_TRUE(iter != c.end());
    ASSERT_EQ(keyOf(*iter), key);
    Iterator const iterCopy{iter};
    EXPECT_TRUE(iter == iterCopy);
    Iterator iterAssigned;
    iterAssigned = iterCopy;
    EXPECT_TRUE(iterCopy == iterAssigned);

    ConstIterator const constIter{std::as_const(c).find(key)};
    ConstIterator const constIterCopy{constIter};
    EXPECT_TRUE(constIter == constIterCopy);
    ConstIterator constIterAssigned;
    constIterAssigned = constIterCopy;
    EXPECT_TRUE(constIterCopy == constIterAssigned);

    EXPECT_TRUE(iter == constIter);
    EXPECT_TRUE(constIterCopy == iterCopy);

    ConstIterator const fromIter{iter};
    EXPECT_TRUE(fromIter == constIter);
    ConstIterator fromAssigned;
    fromAssigned = iterAssigned;
    EXPECT_TRUE(fromAssigned == fromIter);

    for (auto const& converted :
         {constIter, constIterCopy, constIterAssigned, fromIter, fromAssigned})
    {
        ASSERT_TRUE(converted != c.cend());
        EXPECT_EQ(&*converted, &*iter);
        EXPECT_EQ(converted.operator->(), &*iter);
        EXPECT_EQ(converted.when(), iter.when());
    }
    EXPECT_FALSE(constIter == c.cend());
    EXPECT_FALSE(constIter == std::next(constIter));
}

TYPED_TEST(AgedOrderedAssociativeContainer, reverse_iterator_converts_to_const_reverse_iterator)
{
    using ReverseIterator = TypeParam::ReverseIterator;
    using ConstReverseIterator = TypeParam::ConstReverseIterator;

    auto const& v = this->values;
    auto const lastKey = keyOf(v.back());
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);

    ReverseIterator const iter{c.rbegin()};
    ASSERT_TRUE(iter != c.rend());
    ASSERT_EQ(keyOf(*iter), lastKey);
    ReverseIterator const iterCopy{iter};
    EXPECT_TRUE(iter == iterCopy);
    ReverseIterator iterAssigned;
    iterAssigned = iterCopy;
    EXPECT_TRUE(iterCopy == iterAssigned);

    ConstReverseIterator const constIter{c.crbegin()};
    ConstReverseIterator const constIterCopy{constIter};
    EXPECT_TRUE(constIter == constIterCopy);
    ConstReverseIterator constIterAssigned;
    constIterAssigned = constIterCopy;
    EXPECT_TRUE(constIterCopy == constIterAssigned);

    EXPECT_TRUE(iter == constIter);
    EXPECT_TRUE(constIterCopy == iterCopy);

    ConstReverseIterator const fromIter{iter};
    EXPECT_TRUE(fromIter == constIter);
    constIterAssigned = iterCopy;
    EXPECT_TRUE(fromIter == constIterAssigned);

    // A reverse iterator has an explicit constructor from a forward iterator. touch() and
    // erase() do not accept a reverse iterator, which only a compile error can show.
    ReverseIterator const fromForward{c.end()};
    ConstReverseIterator const constFromForward{c.end()};
    ConstReverseIterator const constFromConstForward{c.cend()};
    EXPECT_TRUE(fromForward == iter);
    EXPECT_TRUE(constFromForward == iter);
    EXPECT_TRUE(constFromConstForward == iter);

    for (auto const& converted :
         {constIter, constIterAssigned, fromIter, constFromForward, constFromConstForward})
    {
        ASSERT_TRUE(converted != c.crend());
        EXPECT_EQ(&*converted, &*iter);
        EXPECT_EQ(converted.when(), iter.when());
    }
    ASSERT_TRUE(fromForward != c.rend());
    EXPECT_EQ(&*fromForward, &*iter);
    EXPECT_FALSE(constIter == c.crend());
    EXPECT_FALSE(constIter == std::next(constIter));
}

TYPED_TEST(AgedAssociativeContainer, insert_and_emplace_add_each_value_as_the_youngest)
{
    auto const& v = this->values;

    forEachInsertForm<TypeParam>([&](char const* form, auto const& insert) {
        SCOPED_TRACE(form);
        TypeParam c(this->clock);
        for (auto const& value : v | std::views::reverse)
        {
            ++this->clock;
            auto const result = insert(c, value);
            expectInsertedFlag(result, true);
            auto const position = positionOf(result);
            ASSERT_TRUE(position != c.end());
            EXPECT_EQ(Value<TypeParam>(*position), value);
            EXPECT_EQ(position.when(), this->clock.now());
        }
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keysOf(v))));
    });
}

TYPED_TEST(AgedAssociativeContainer, insert_of_a_range_adds_each_value)
{
    auto const& v = this->values;

    {
        TypeParam c(this->clock);
        c.insert(v.rbegin(), v.rend());
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keysOf(v))));
    }
    {
        TypeParam c(this->clock);
        withInitList<TypeParam>([&c](auto const& list) { c.insert(list); });
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, keysOf(v)));
    }
}

TYPED_TEST(AgedUniqueContainer, insert_of_a_key_that_exists_changes_nothing)
{
    auto const& v = this->values;

    forEachInsertForm<TypeParam>([&](char const* form, auto const& insert) {
        SCOPED_TRACE(form);
        TypeParam c(this->clock);
        fillInReverseKeyOrder(c, this->clock, v);
        auto const ages = agesOf(c);
        ++this->clock;

        for (auto const& value : v)
        {
            auto const result = insert(c, withOtherMapped<TypeParam>(value));
            expectInsertedFlag(result, false);
            EXPECT_TRUE(positionOf(result) == c.find(keyOf(value))) << keyOf(value);
        }
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        EXPECT_EQ(agesOf(c), ages);
    });
}

TYPED_TEST(AgedMultiContainer, insert_of_a_key_that_exists_adds_an_element)
{
    auto const& v = this->values;
    auto const keys = keysOf(v);

    forEachInsertForm<TypeParam>([&](char const* form, auto const& insert) {
        SCOPED_TRACE(form);
        TypeParam c(this->clock);
        fillInReverseKeyOrder(c, this->clock, v);
        Values<TypeParam> expected(v.rbegin(), v.rend());

        for (auto const& value : v)
        {
            ++this->clock;
            auto const second = withOtherMapped<TypeParam>(value);
            auto const position = positionOf(insert(c, second));
            ASSERT_TRUE(position != c.end());
            EXPECT_EQ(Value<TypeParam>(*position), second);
            EXPECT_EQ(position.when(), this->clock.now());
            expected.push_back(second);
        }

        // An ordered container must have each second value after the first value of its key.
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
        auto ageOrder = reversed(keys);
        ageOrder.insert(ageOrder.end(), keys.begin(), keys.end());
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, ageOrder));

        for (auto const& value : v)
        {
            auto const key = keyOf(value);
            EXPECT_EQ(c.count(key), 2u) << key;

            auto const range = c.equalRange(key);
            Values<TypeParam> found(range.first, range.second);
            Values<TypeParam> wanted{value, withOtherMapped<TypeParam>(value)};
            std::ranges::sort(found);
            std::ranges::sort(wanted);
            EXPECT_EQ(found, wanted) << key;
            if constexpr (!TypeParam::IsUnorderedType::value)
            {
                // The times give the order of two values that are equal, as in a set type.
                ASSERT_EQ(std::distance(range.first, range.second), 2) << key;
                EXPECT_LT(range.first.when(), std::next(range.first).when()) << key;
            }

            auto const constRange = std::as_const(c).equalRange(key);
            EXPECT_TRUE(constRange.first == range.first);
            EXPECT_TRUE(constRange.second == range.second);
        }
    });
}

TYPED_TEST(AgedAssociativeContainer, when_gives_the_time_of_the_insert_by_the_clock)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    TypeParam c(this->clock);
    EXPECT_EQ(&c.clock(), &this->clock);
    EXPECT_EQ(&std::as_const(c).clock(), &this->clock);

    auto const start = this->clock.now();
    fillInReverseKeyOrder(c, this->clock, v);

    std::map<Key, TimePoint> expected;
    auto time = start;
    for (auto const& key : reversed(keysOf(v)))
        expected[key] = (time += 1s);

    auto const expectTimes = [&expected](auto first, auto const last) {
        auto count = 0uz;
        for (; first != last; ++first, ++count)
            EXPECT_EQ(first.when(), expected.at(keyOf(*first))) << keyOf(*first);
        EXPECT_EQ(count, expected.size());
    };
    expectTimes(c.begin(), c.end());
    expectTimes(c.cbegin(), c.cend());
    expectTimes(c.chronological.begin(), c.chronological.end());
    expectTimes(c.chronological.cbegin(), c.chronological.cend());
    expectTimes(c.chronological.rbegin(), c.chronological.rend());
    expectTimes(c.chronological.crbegin(), c.chronological.crend());

    ASSERT_TRUE(c.chronological.begin() != c.chronological.end());
    ASSERT_TRUE(c.chronological.rbegin() != c.chronological.rend());
    EXPECT_EQ(c.chronological.begin().when(), start + 1s);
    EXPECT_EQ(c.chronological.rbegin().when(), this->clock.now());
}

TYPED_TEST(AgedAssociativeContainer, touch_makes_an_element_the_youngest_at_the_time_of_the_clock)
{
    auto const& v = this->values;
    auto const keys = keysOf(v);
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto ages = agesOf(c);

    auto const expectTouched = [&](Key const& key) {
        std::erase_if(ages, [&key](auto const& age) { return age.first == key; });
        ages.emplace_back(key, this->clock.now());
        EXPECT_EQ(agesOf(c), ages) << key;
    };

    for (auto const& key : keys)
    {
        ++this->clock;
        typename TypeParam::Iterator const found = c.find(key);
        ASSERT_TRUE(found != c.end());
        c.touch(found);
        expectTouched(key);
    }
    for (auto const& key : reversed(keys))
    {
        ++this->clock;
        typename TypeParam::ConstIterator const found = std::as_const(c).find(key);
        ASSERT_TRUE(found != c.cend());
        c.touch(found);
        expectTouched(key);
    }
    // An element becomes the youngest also if the clock did not move.
    for (auto i = 0uz; i < keys.size(); ++i)
    {
        auto const oldest = c.chronological.begin();
        ASSERT_TRUE(oldest != c.chronological.end());
        auto const key = keyOf(*oldest);
        c.touch(oldest);
        expectTouched(key);
    }
    ++this->clock;
    {
        auto const oldest = c.chronological.cbegin();
        ASSERT_TRUE(oldest != c.chronological.cend());
        auto const key = keyOf(*oldest);
        c.touch(oldest);
        expectTouched(key);
    }

    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
}

TYPED_TEST(AgedAssociativeContainer, expire_removes_the_elements_of_the_given_age_or_older)
{
    using namespace std::chrono_literals;
    auto const& v = this->values;
    auto const keys = keysOf(v);
    TypeParam c(this->clock);
    // The ages are 4 s for the last key to 0 s for the first key.
    fillInReverseKeyOrder(c, this->clock, v);
    ASSERT_EQ(c.size(), 5u);

    EXPECT_EQ(expire(c, 5s), 0u);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));

    // An element that has exactly the given age expires.
    EXPECT_EQ(expire(c, 3s), 2u);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<TypeParam>(v.begin(), v.begin() + 3)));
    ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, {keys[2], keys[1], keys[0]}));

    this->clock.advance(10s);
    EXPECT_EQ(expire(c, 11s), 2u);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<TypeParam>(v.begin(), v.begin() + 1)));

    EXPECT_EQ(expire(c, 0s), 1u);
    EXPECT_TRUE(c.empty());
    EXPECT_EQ(expire(c, 0s), 0u);
}

TYPED_TEST(AgedAssociativeContainer, lookup_finds_only_the_keys_of_the_container)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    auto const& constC = std::as_const(c);

    for (auto const& value : v)
    {
        auto const key = keyOf(value);
        EXPECT_EQ(constC.count(key), 1u) << key;

        auto const found = c.find(key);
        ASSERT_TRUE(found != c.end()) << key;
        EXPECT_EQ(Value<TypeParam>(*found), value);
        EXPECT_TRUE(constC.find(key) == found) << key;

        auto const range = c.equalRange(key);
        EXPECT_TRUE(range.first == found) << key;
        EXPECT_TRUE(range.second == std::next(found)) << key;
        auto const constRange = constC.equalRange(key);
        EXPECT_TRUE(constRange.first == found) << key;
        EXPECT_TRUE(constRange.second == std::next(found)) << key;
    }

    // The keys are before, between and after the keys of the container.
    for (Key const missing : {"aardvark", "blueberry", kExtraKey})
    {
        EXPECT_EQ(constC.count(missing), 0u) << missing;
        EXPECT_TRUE(c.find(missing) == c.end()) << missing;
        EXPECT_TRUE(constC.find(missing) == constC.end()) << missing;
        auto const range = c.equalRange(missing);
        EXPECT_TRUE(range.first == range.second) << missing;
        auto const constRange = constC.equalRange(missing);
        EXPECT_TRUE(constRange.first == constRange.second) << missing;
    }
}

TYPED_TEST(AgedAssociativeContainer, lookup_accepts_a_value_that_converts_to_the_key)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    char const* const literal = "banana";
    Key const key = literal;

    auto const found = c.find(literal);
    ASSERT_TRUE(found != c.end());
    EXPECT_TRUE(found == c.find(key));
    EXPECT_TRUE(std::as_const(c).find(literal) == found);
    EXPECT_EQ(c.count(literal), 1u);
    EXPECT_TRUE(c.equalRange(literal).first == found);
    EXPECT_TRUE(std::as_const(c).equalRange(literal).first == found);
    EXPECT_EQ(c.count("blueberry"), 0u);
}

TYPED_TEST(AgedOrderedAssociativeContainer, lower_and_upper_bound_enclose_the_equal_keys)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    // Only a container with equal keys takes this value.
    c.insert(v[1]);
    ASSERT_EQ(c.count(keyOf(v[1])), TypeParam::IsMultiType::value ? 2u : 1u);
    auto const& constC = std::as_const(c);

    for (auto const& key : keysOf(v))
    {
        auto const lower = c.lowerBound(key);
        auto const upper = c.upperBound(key);
        ASSERT_TRUE(lower != c.end()) << key;
        EXPECT_EQ(keyOf(*lower), key);
        EXPECT_TRUE(lower == c.begin() || keyOf(*std::prev(lower)) < key) << key;
        EXPECT_EQ(static_cast<std::size_t>(std::distance(lower, upper)), c.count(key)) << key;
        EXPECT_TRUE(upper == c.end() || key < keyOf(*upper)) << key;

        EXPECT_TRUE(constC.lowerBound(key) == lower) << key;
        EXPECT_TRUE(constC.upperBound(key) == upper) << key;
        auto const range = c.equalRange(key);
        EXPECT_TRUE(range.first == lower) << key;
        EXPECT_TRUE(range.second == upper) << key;
    }

    // Both bounds of a key that the container does not have give the next key.
    Key const before = "aardvark";
    Key const between = "blueberry";
    Key const after = kExtraKey;
    EXPECT_TRUE(c.lowerBound(before) == c.begin());
    EXPECT_TRUE(c.upperBound(before) == c.begin());
    EXPECT_TRUE(c.lowerBound(between) == c.find(keyOf(v[2])));
    EXPECT_TRUE(c.upperBound(between) == c.find(keyOf(v[2])));
    EXPECT_TRUE(constC.lowerBound(between) == c.find(keyOf(v[2])));
    EXPECT_TRUE(constC.upperBound(between) == c.find(keyOf(v[2])));
    EXPECT_TRUE(c.lowerBound(after) == c.end());
    EXPECT_TRUE(c.upperBound(after) == c.end());
}

TYPED_TEST(AgedAssociativeContainer, touch_of_a_key_makes_its_elements_the_newest)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    auto const key = keyOf(v.front());
    if constexpr (TypeParam::IsMultiType::value)
        c.insert(v.front());
    auto const count = c.count(key);
    ASSERT_EQ(count, TypeParam::IsMultiType::value ? 2u : 1u);
    auto const before = this->clock.now();
    ++this->clock;

    EXPECT_EQ(c.touch(key), count);
    EXPECT_EQ(c.touch(Key("missing")), 0u);

    ASSERT_EQ(c.size(), v.size() + count - 1);
    ASSERT_EQ(
        std::distance(c.chronological.cbegin(), c.chronological.cend()),
        static_cast<std::ptrdiff_t>(c.size()));
    auto newest = c.chronological.crbegin();
    for (auto i = 0uz; i < count; ++i, ++newest)
    {
        EXPECT_EQ(keyOf(*newest), key);
        EXPECT_EQ(newest.when(), this->clock.now());
    }
    EXPECT_EQ(newest.when(), before);
    EXPECT_EQ(c.chronological.cbegin().when(), before);
}

TYPED_TEST(AgedAssociativeContainer, iterator_to_finds_the_element_of_a_value)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);

    for (auto iter = c.begin(); iter != c.end(); ++iter)
    {
        EXPECT_TRUE(c.iteratorTo(*iter) == iter);
        EXPECT_TRUE(std::as_const(c).iteratorTo(*iter) == iter);
    }
    auto& chronological = c.chronological;
    for (auto iter = chronological.begin(); iter != chronological.end(); ++iter)
    {
        EXPECT_TRUE(chronological.iteratorTo(*iter) == iter);
        EXPECT_TRUE(std::as_const(chronological).iteratorTo(*iter) == iter);
    }
}

TYPED_TEST(AgedUniqueMapContainer, subscript_creates_an_element)
{
    auto const& v = this->values;

    {
        TypeParam c(this->clock);
        for (auto const& value : v | std::views::reverse)
        {
            ++this->clock;
            auto& mapped = c[value.first];
            EXPECT_EQ(mapped, Mapped{});
            auto const created = c.find(value.first);
            ASSERT_TRUE(created != c.end()) << value.first;
            EXPECT_EQ(created.when(), this->clock.now());
            mapped = value.second;
        }
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keysOf(v))));
    }
    {
        TypeParam c(this->clock);
        for (auto value : v)
            c[std::move(value.first)] = value.second;
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, keysOf(v)));
    }
}

TYPED_TEST(AgedUniqueMapContainer, subscript_of_a_key_that_exists_gives_its_element)
{
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto const ages = agesOf(c);
    ++this->clock;

    for (auto const& value : v)
    {
        auto const found = c.find(value.first);
        ASSERT_TRUE(found != c.end()) << value.first;
        EXPECT_EQ(&c[value.first], &found->second) << value.first;
        auto key = value.first;
        EXPECT_EQ(c[std::move(key)], value.second) << value.first;
    }
    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    EXPECT_EQ(agesOf(c), ages);

    c[v[0].first] = kExtraMapped;
    auto const changed = c.find(v[0].first);
    ASSERT_TRUE(changed != c.end());
    EXPECT_EQ(changed->second, kExtraMapped);
}

TYPED_TEST(AgedUniqueMapContainer, at_gives_the_mapped_value_or_throws)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    auto const& constC = std::as_const(c);

    for (auto const& value : v)
    {
        EXPECT_EQ(c.at(value.first), value.second) << value.first;
        EXPECT_EQ(constC.at(value.first), value.second) << value.first;
        auto const found = c.find(value.first);
        ASSERT_TRUE(found != c.end()) << value.first;
        EXPECT_EQ(&c.at(value.first), &found->second) << value.first;
        EXPECT_EQ(&constC.at(value.first), &found->second) << value.first;
    }
    EXPECT_EQ(c.at("banana"), v[1].second);

    c.at(v[0].first) = kExtraMapped;
    EXPECT_EQ(constC.at(v[0].first), kExtraMapped);

    Key const missing = kExtraKey;
    EXPECT_THROW(static_cast<void>(c.at(missing)), std::out_of_range);
    EXPECT_THROW(static_cast<void>(constC.at(missing)), std::out_of_range);
    EXPECT_EQ(c.size(), v.size());
    EXPECT_EQ(c.count(missing), 0u);
}

TYPED_TEST(AgedUniqueMapContainer, mapped_value_can_change_through_an_iterator)
{
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    auto const ages = agesOf(c);

    auto const first = c.find(v[0].first);
    ASSERT_TRUE(first != c.end());
    first->second = kExtraMapped;
    EXPECT_EQ(c.at(v[0].first), kExtraMapped);

    // The oldest element has the last key.
    ASSERT_EQ(c.size(), v.size());
    ASSERT_TRUE(c.chronological.begin() != c.chronological.end());
    ASSERT_TRUE(c.chronological.rbegin() != c.chronological.rend());
    c.chronological.begin()->second = kExtraMapped + 1;
    EXPECT_EQ(c.at(v.back().first), kExtraMapped + 1);
    c.chronological.rbegin()->second = kExtraMapped + 2;
    EXPECT_EQ(c.at(v[0].first), kExtraMapped + 2);

    EXPECT_EQ(agesOf(c), ages);
}

TYPED_TEST(AgedAssociativeContainer, clear_removes_each_element_and_keeps_the_container_usable)
{
    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);

    c.clear();
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<TypeParam>{}));
    EXPECT_TRUE(c.begin() == c.end());
    EXPECT_TRUE(c.chronological.begin() == c.chronological.end());
    for (auto const& value : v)
        EXPECT_EQ(c.count(keyOf(value)), 0u) << keyOf(value);

    c.clear();
    EXPECT_TRUE(c.empty());

    auto const start = this->clock.now();
    fillInReverseKeyOrder(c, this->clock, v);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    ASSERT_NO_FATAL_FAILURE(expectAgeOrder(c, reversed(keysOf(v))));
    ASSERT_TRUE(c.chronological.begin() != c.chronological.end());
    EXPECT_GT(c.chronological.begin().when(), start);
}

TYPED_TEST(AgedAssociativeContainer, erase_of_one_element_returns_the_next_iterator)
{
    ASSERT_GT(this->values.size(), 4u);
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(c, c.cbegin(), c.cend()));
        EXPECT_TRUE(c.empty());
    }
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        auto& chronological = c.chronological;
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(c, chronological.begin(), chronological.end()));
        EXPECT_TRUE(c.empty());
    }
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        ASSERT_EQ(c.size(), this->values.size());
        ASSERT_NO_FATAL_FAILURE(
            expectEraseEach(c, std::next(c.begin()), lastBefore(c.begin(), c.end())));
        EXPECT_EQ(c.size(), 2u);
    }
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        auto& chronological = c.chronological;
        ASSERT_EQ(
            std::distance(chronological.begin(), chronological.end()),
            static_cast<std::ptrdiff_t>(this->values.size()));
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(
            c,
            std::next(chronological.begin()),
            lastBefore(chronological.begin(), chronological.end())));
        EXPECT_EQ(c.size(), 2u);
    }
}

TYPED_TEST(AgedAssociativeContainer, erase_of_a_range_keeps_the_elements_outside_the_range)
{
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        ASSERT_NO_FATAL_FAILURE(expectEraseMiddle(c, c));
    }
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        ASSERT_NO_FATAL_FAILURE(expectEraseMiddle(c, c.chronological));
    }
    {
        TypeParam c(this->clock);
        fillInThePast(c, this->clock, this->values);
        auto const ages = agesOf(c);
        EXPECT_TRUE(c.erase(c.begin(), c.begin()) == c.begin());
        EXPECT_EQ(agesOf(c), ages);
        EXPECT_TRUE(c.erase(c.begin(), c.end()) == c.end());
        EXPECT_TRUE(c.empty());
        EXPECT_TRUE(c.chronological.begin() == c.chronological.end());
    }
}

TYPED_TEST(AgedAssociativeContainer, erase_of_a_key_removes_each_element_with_the_key)
{
    auto const& v = this->values;
    std::size_t const perKey = TypeParam::IsMultiType::value ? 2 : 1;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    // Only a container with equal keys takes these values.
    for (auto const& value : v)
    {
        ++this->clock;
        c.insert(withOtherMapped<TypeParam>(value));
    }
    ASSERT_EQ(c.size(), perKey * v.size());
    auto const ages = agesOf(c);
    auto size = c.size();

    EXPECT_EQ(c.erase(Key(kExtraKey)), 0u);
    EXPECT_EQ(c.erase(kExtraKey), 0u);
    EXPECT_EQ(agesOf(c), ages);

    // The last key is erased first, and one key is erased through a type that converts to it.
    for (auto const& key : {keyOf(v.back()), keyOf(v[1]), keyOf(v[0])})
    {
        EXPECT_EQ(key == keyOf(v[1]) ? c.erase(key.c_str()) : c.erase(key), perKey) << key;
        size -= perKey;
        ASSERT_EQ(c.size(), size) << key;
        EXPECT_EQ(c.count(key), 0u) << key;
        EXPECT_TRUE(c.find(key) == c.end()) << key;
        EXPECT_EQ(c.erase(key), 0u) << key;
        ASSERT_NO_FATAL_FAILURE(expectAgesKept(c, ages));
    }

    Values<TypeParam> expected;
    for (auto const& value : Values<TypeParam>(v.begin() + 2, v.end() - 1))
    {
        expected.push_back(value);
        if constexpr (TypeParam::IsMultiType::value)
            expected.push_back(withOtherMapped<TypeParam>(value));
    }
    ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));

    for (auto const& value : v)
        c.erase(keyOf(value));
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<TypeParam>{}));
    EXPECT_EQ(c.erase(keyOf(v[0])), 0u);

    c.insert(this->extra);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, Values<TypeParam>{this->extra}));
}

TYPED_TEST(AgedAssociativeContainer, equality_compares_the_keys)
{
    auto const& v = this->values;
    TypeParam const c1(v.begin(), v.end(), this->clock);
    TypeParam const empty(this->clock);

    // The order of the insertions and the times have no effect.
    ++this->clock;
    TypeParam c2(v.rbegin(), v.rend(), this->clock);
    EXPECT_TRUE(c1 == c2);
    EXPECT_FALSE(c1 != c2);
    EXPECT_TRUE(empty == TypeParam(this->clock));
    EXPECT_FALSE(c1 == empty);
    EXPECT_TRUE(c1 != empty);
    EXPECT_TRUE(empty != c1);

    c2.erase(c2.find(keyOf(v[2])));
    EXPECT_FALSE(c1 == c2);
    EXPECT_TRUE(c1 != c2);
    EXPECT_FALSE(c2 == c1);
    EXPECT_TRUE(c2 != c1);

    // The sizes are equal and one key is different.
    c2.insert(this->extra);
    ASSERT_EQ(c1.size(), c2.size());
    EXPECT_FALSE(c1 == c2);
    EXPECT_TRUE(c1 != c2);

    // The comparison ignores the mapped values. AgedUnorderedMultimap does not obey this rule,
    // so this test has no expectation for it.
    if constexpr (
        TypeParam::IsMapType::value &&
        !(TypeParam::IsUnorderedType::value && TypeParam::IsMultiType::value))
    {
        TypeParam c3(this->clock);
        for (auto const& value : v)
            c3.insert(withOtherMapped<TypeParam>(value));
        EXPECT_TRUE(c1 == c3);
        EXPECT_FALSE(c1 != c3);
    }
}

TYPED_TEST(AgedMultiContainer, equality_counts_the_equal_keys)
{
    auto const& v = this->values;
    TypeParam c1(v.begin(), v.end(), this->clock);
    TypeParam c2(v.begin(), v.end(), this->clock);
    c1.insert(v[0]);
    c2.insert(v[1]);
    ASSERT_EQ(c1.size(), c2.size());
    EXPECT_FALSE(c1 == c2);
    EXPECT_TRUE(c1 != c2);

    c1.insert(v[1]);
    c2.insert(v[0]);
    EXPECT_TRUE(c1 == c2);
    EXPECT_FALSE(c1 != c2);
}

TYPED_TEST(AgedOrderedAssociativeContainer, comparison_is_lexicographical)
{
    auto const& v = this->values;
    TypeParam const c1(v.begin(), v.end(), this->clock);
    TypeParam c2(v.begin(), v.end(), this->clock);
    c2.erase(c2.cbegin());

    EXPECT_TRUE(c1 != c2);
    EXPECT_FALSE(c1 == c2);
    EXPECT_TRUE(c1 < c2);
    EXPECT_TRUE(c1 <= c2);
    EXPECT_FALSE(c1 > c2);
    EXPECT_FALSE(c1 >= c2);

    // A container orders before a container that it is the start of.
    TypeParam const start(v.begin(), v.end() - 1, this->clock);
    EXPECT_TRUE(start < c1);
    EXPECT_TRUE(start <= c1);
    EXPECT_TRUE(c1 > start);
    EXPECT_TRUE(c1 >= start);
    EXPECT_FALSE(c1 < start);

    TypeParam const same(v.rbegin(), v.rend(), this->clock);
    EXPECT_FALSE(c1 < same);
    EXPECT_FALSE(c1 > same);
    EXPECT_TRUE(c1 <= same);
    EXPECT_TRUE(c1 >= same);
}

TYPED_TEST(AgedOrderedAssociativeContainer, observers_give_the_comparisons)
{
    TypeParam const c(this->clock);
    typename TypeParam::ValueType const first(this->values[0]);
    typename TypeParam::ValueType const second(this->values[1]);

    EXPECT_TRUE(c.keyComp()(keyOf(first), keyOf(second)));
    EXPECT_FALSE(c.keyComp()(keyOf(second), keyOf(first)));
    EXPECT_TRUE(c.valueComp()(first, second));
    EXPECT_FALSE(c.valueComp()(second, first));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, observers_give_the_hash_and_the_key_equality)
{
    TypeParam const c(this->clock);
    auto const first = keyOf(this->values[0]);
    auto const second = keyOf(this->values[1]);

    EXPECT_EQ(c.hashFunction()(first), std::hash<Key>()(first));
    EXPECT_TRUE(c.keyEq()(first, first));
    EXPECT_FALSE(c.keyEq()(first, second));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, rehash_keeps_the_elements_and_their_iterators)
{
    using Iterator = TypeParam::Iterator;
    using ValueType = TypeParam::ValueType;

    /**
     * An iterator to an element, the address of the element and its key, from before the rehash.
     */
    struct Held
    {
        Iterator position;
        ValueType const* address;
        Key key;
    };

    auto const& v = this->values;
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, v);
    std::vector<Held> held;
    for (auto iter = c.begin(); iter != c.end(); ++iter)
        held.push_back({iter, &*iter, keyOf(*iter)});
    auto const ages = agesOf(c);
    auto const buckets = (8 * c.bucketCount()) + 1;

    c.rehash(buckets);

    EXPECT_GE(c.bucketCount(), buckets);
    for (auto const& element : held)
    {
        ASSERT_TRUE(c.find(element.key) == element.position) << element.key;
        ASSERT_EQ(&*element.position, element.address) << element.key;
    }
    EXPECT_EQ(agesOf(c), ages);
    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, insert_adds_buckets_and_keeps_the_iterators)
{
    auto const& first = this->values[0];
    TypeParam c(this->clock);
    auto const held = positionOf(c.insert(first));
    ASSERT_TRUE(held != c.end());
    auto const* const address = &*held;
    auto const buckets = c.bucketCount();
    ASSERT_LT(buckets, kGrowthCount);

    for (auto i = 0uz; i < kGrowthCount; ++i)
    {
        c.insert(makeValue<TypeParam>(numberedKey(i), static_cast<Mapped>(i)));
        ASSERT_LE(c.loadFactor(), c.maxLoadFactor()) << i;
    }

    ASSERT_EQ(c.size(), kGrowthCount + 1);
    EXPECT_GT(c.bucketCount(), buckets);
    EXPECT_GE(c.maxBucketCount(), c.bucketCount());
    EXPECT_FLOAT_EQ(
        c.loadFactor(), static_cast<float>(c.size()) / static_cast<float>(c.bucketCount()));
    ASSERT_TRUE(c.find(keyOf(first)) == held);
    EXPECT_EQ(&*held, address);
    for (auto i = 0uz; i < kGrowthCount; ++i)
        ASSERT_EQ(c.count(numberedKey(i)), 1u) << i;
    ASSERT_NO_FATAL_FAILURE(expectBuckets(c));
    ASSERT_NO_FATAL_FAILURE(expectBuckets(std::as_const(c)));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, reserve_makes_room_for_the_given_number_of_elements)
{
    TypeParam c(this->clock);

    c.reserve(kGrowthCount);

    auto const buckets = c.bucketCount();
    EXPECT_GE(static_cast<float>(buckets) * c.maxLoadFactor(), static_cast<float>(kGrowthCount));
    for (auto i = 0uz; i < kGrowthCount; ++i)
        c.insert(makeValue<TypeParam>(numberedKey(i), static_cast<Mapped>(i)));
    EXPECT_EQ(c.size(), kGrowthCount);
    EXPECT_EQ(c.bucketCount(), buckets);
}

TYPED_TEST(AgedUnorderedAssociativeContainer, max_load_factor_can_increase)
{
    constexpr float kRaised = 4.f;
    TypeParam c(this->clock);
    EXPECT_FLOAT_EQ(c.maxLoadFactor(), 1.f);

    c.maxLoadFactor(kRaised);
    EXPECT_FLOAT_EQ(c.maxLoadFactor(), kRaised);

    for (auto i = 0uz; i < kGrowthCount; ++i)
    {
        c.insert(makeValue<TypeParam>(numberedKey(i), static_cast<Mapped>(i)));
        ASSERT_LE(c.loadFactor(), kRaised) << i;
    }
    for (auto i = 0uz; i < kGrowthCount; ++i)
        ASSERT_EQ(c.count(numberedKey(i)), 1u) << i;
}

TYPED_TEST(AgedAssociativeContainer, allocator_with_state_frees_what_it_allocated)
{
    using Allocator = TrackingAllocator<Value<TypeParam>>;
    using Cont = Rebuilt<TypeParam, Key, std::hash<Key>, Allocator>;

    auto const& v = this->values;
    Values<TypeParam> const other{this->extra};
    TrackingLog log;
    {
        Allocator const first(log, 1);
        Allocator const second(log, 2);
        Cont const source(v.begin(), v.end(), this->clock, first);
        EXPECT_TRUE(source.getAllocator() == first);
        EXPECT_GE(log.live.size(), v.size());

        {
            SCOPED_TRACE("copy construction");
            Cont c(source);
            EXPECT_TRUE(c.getAllocator() == first);
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        }
        {
            SCOPED_TRACE("copy construction with an allocator");
            Cont c(source, second);
            EXPECT_TRUE(c.getAllocator() == second);
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        }
        {
            SCOPED_TRACE("move construction");
            Cont from(source, second);
            Cont c(std::move(from));
            EXPECT_TRUE(c.getAllocator() == second);
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        }
        {
            SCOPED_TRACE("move construction with an allocator");
            Cont from(source);
            Cont c(std::move(from), second);
            EXPECT_TRUE(c.getAllocator() == second);
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        }
        {
            SCOPED_TRACE("copy assignment");
            Cont c(this->clock, second);
            c.insert(this->extra);
            c = source;
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
            c.insert(this->extra);
            EXPECT_EQ(c.count(keyOf(this->extra)), 1u);
        }
        {
            SCOPED_TRACE("move assignment");
            Cont from(source);
            Cont c(this->clock, second);
            c.insert(this->extra);
            c = std::move(from);
            ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
            c.insert(this->extra);
            EXPECT_EQ(c.count(keyOf(this->extra)), 1u);
        }
        {
            SCOPED_TRACE("swap");
            Cont c1(source);
            Cont c2(this->clock, second);
            c2.insert(this->extra);
            c1.swap(c2);
            EXPECT_TRUE(c1.getAllocator() == second);
            EXPECT_TRUE(c2.getAllocator() == first);
            ASSERT_NO_FATAL_FAILURE(expectContents(c1, other));
            ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
            c1.insert(v[0]);
            c2.insert(this->extra);
            EXPECT_EQ(c1.size(), 2u);
            EXPECT_EQ(c2.size(), v.size() + 1);
        }
        ASSERT_NO_FATAL_FAILURE(expectRanges(source, v));
    }
    EXPECT_TRUE(log.live.empty());
    EXPECT_EQ(log.mismatches, 0u);
}

TYPED_TEST(AgedAssociativeContainer, emplace_that_throws_changes_nothing)
{
    using Allocator = TrackingAllocator<ValueFor<TypeParam, Fragile>>;
    using Cont = Rebuilt<TypeParam, Fragile, FragileHash, Allocator>;

    TrackingLog log;
    {
        Cont c(this->clock, Allocator(log, 1));
        ++this->clock;
        emplaceFragile(c, 1, false, false);
        ++this->clock;
        emplaceFragile(c, 2, false, true);
        ASSERT_EQ(c.size(), 2u);
        auto const ages = agesOf(c);
        auto const blocks = log.live.size();
        ++this->clock;

        for (bool const hint : {false, true})
        {
            SCOPED_TRACE(hint ? "emplaceHint" : "emplace");
            EXPECT_THROW(emplaceFragile(c, 3, true, hint), std::runtime_error);
            EXPECT_EQ(log.live.size(), blocks);
            EXPECT_EQ(c.size(), 2u);
            EXPECT_EQ(agesOf(c), ages);
            EXPECT_EQ(c.count(Fragile(1, false)), 1u);
            EXPECT_EQ(c.count(Fragile(2, false)), 1u);
            EXPECT_EQ(c.count(Fragile(3, false)), 0u);
        }

        emplaceFragile(c, 3, false, false);
        ASSERT_EQ(c.size(), 3u);
        EXPECT_EQ(c.count(Fragile(3, false)), 1u);
        ASSERT_TRUE(c.chronological.rbegin() != c.chronological.rend());
        EXPECT_EQ(keyOf(*c.chronological.rbegin()), Fragile(3, false));

        // A container with unique keys must free the element that it does not take.
        emplaceFragile(c, 1, false, false);
        emplaceFragile(c, 1, false, true);
        EXPECT_EQ(c.count(Fragile(1, false)), TypeParam::IsMultiType::value ? 3u : 1u);
    }
    EXPECT_TRUE(log.live.empty());
    EXPECT_EQ(log.mismatches, 0u);
}

namespace {

// The allocator identifiers of the two containers of an assignment.
constexpr int kTargetId = 1;
constexpr int kSourceId = 2;

// The allocator tags of the two containers of an assignment.
constexpr int kTargetTag = 10;
constexpr int kSourceTag = 20;

// The numbers of elements of the two containers of an assignment.
constexpr int kTargetSize = 7;
constexpr int kSourceSize = 5;

/**
 * A TrackingAllocator that states whether it goes along in an assignment of a container.
 *
 * Two allocators with the same identifier are equal, also if their tags are different.
 *
 * @tparam T The type to allocate.
 * @tparam OnCopy true if the allocator propagates on a copy assignment of a container.
 * @tparam OnMove true if the allocator propagates on a move assignment of a container.
 */
template <class T, bool OnCopy, bool OnMove>
struct PropagatingAllocator : TrackingAllocator<T>
{
    // Required by std::allocator_traits.
    // NOLINTBEGIN(readability-identifier-naming)
    using propagate_on_container_copy_assignment = std::bool_constant<OnCopy>;
    using propagate_on_container_move_assignment = std::bool_constant<OnMove>;

    /**
     * Gives the allocator type for another type to allocate.
     *
     * @tparam U The other type to allocate.
     */
    template <class U>
    struct rebind
    {
        using other = PropagatingAllocator<U, OnCopy, OnMove>;
    };
    // NOLINTEND(readability-identifier-naming)

    // State that the comparison of two allocators ignores.
    int tag;

    /**
     * @param log The record of the storage, which must exist for longer than the allocator.
     * @param id The identifier of the allocator.
     * @param tag The tag of the allocator.
     */
    PropagatingAllocator(TrackingLog& log, int id, int tag)
        : TrackingAllocator<T>(log, id), tag(tag)
    {
    }

    /**
     * @tparam U The type that the other allocator allocates.
     * @param other The allocator to take the identifier, the tag and the record of.
     */
    template <class U>
    PropagatingAllocator(PropagatingAllocator<U, OnCopy, OnMove> const& other) noexcept
        : TrackingAllocator<T>(other), tag(other.tag)
    {
    }
};

template <bool OnCopy, bool OnMove>
using PropagatingSet = detail::AgedOrderedContainer<
    false,
    false,
    int,
    void,
    BaseClock,
    std::less<int>,
    PropagatingAllocator<int, OnCopy, OnMove>>;

template <bool OnCopy, bool OnMove>
using PropagatingUnorderedSet = detail::AgedUnorderedContainer<
    false,
    false,
    int,
    void,
    BaseClock,
    std::hash<int>,
    std::equal_to<int>,
    PropagatingAllocator<int, OnCopy, OnMove>>;

/**
 * A function object whose exchange with another one can throw.
 *
 * @tparam Function The function object type to derive from.
 */
template <class Function>
struct ThrowingSwap : Function
{
    ThrowingSwap() = default;

    /**
     * A copy that the compiler must assume can throw.
     */
    ThrowingSwap(ThrowingSwap const&) noexcept(false)
    {
    }

    /**
     * A copy that the compiler must assume can throw.
     *
     * @return This object.
     */
    ThrowingSwap&
    operator=(ThrowingSwap const&) noexcept(false)
    {
        return *this;
    }
};

/**
 * true if the member swap() and the free swap() of a container type cannot throw.
 *
 * @tparam Cont The container type.
 */
template <class Cont>
constexpr bool kSwapIsNoexcept = noexcept(std::declval<Cont&>().swap(std::declval<Cont&>())) &&
    noexcept(swap(std::declval<Cont&>(), std::declval<Cont&>()));

static_assert(kSwapIsNoexcept<detail::AgedOrderedContainer<false, false, int, void>>);
static_assert(kSwapIsNoexcept<detail::AgedUnorderedContainer<false, false, int, void>>);
static_assert(
    !kSwapIsNoexcept<
        detail::
            AgedOrderedContainer<false, false, int, void, BaseClock, ThrowingSwap<std::less<>>>>);
static_assert(!kSwapIsNoexcept<detail::AgedUnorderedContainer<
                  false,
                  false,
                  int,
                  void,
                  BaseClock,
                  ThrowingSwap<std::hash<int>>>>);
static_assert(!kSwapIsNoexcept<detail::AgedUnorderedContainer<
                  false,
                  false,
                  int,
                  void,
                  BaseClock,
                  std::hash<int>,
                  ThrowingSwap<std::equal_to<>>>>);

using PropagatingTypes = ::testing::Types<
    PropagatingSet<false, false>,
    PropagatingSet<false, true>,
    PropagatingSet<true, false>,
    PropagatingSet<true, true>,
    PropagatingUnorderedSet<false, false>,
    PropagatingUnorderedSet<false, true>,
    PropagatingUnorderedSet<true, false>,
    PropagatingUnorderedSet<true, true>>;

}  // namespace

/**
 * Tests of the allocator that a container has after an assignment.
 *
 * @tparam Cont The container type, with a PropagatingAllocator.
 */
template <class Cont>
struct AgedContainerAllocator : ::testing::Test
{
    /**
     * Make a container with the keys [0, count).
     *
     * @param id The identifier of the allocator of the container.
     * @param count The number of keys.
     * @param tag The tag of the allocator of the container.
     * @return The container.
     */
    Cont
    make(int id, int count, int tag = kTargetTag)
    {
        Cont c(clock, typename Cont::AllocatorType(log, id, tag));
        for (auto i = 0; i < count; ++i)
            c.insert(i);
        return c;
    }

    /**
     * Check that a container has exactly the keys [0, count).
     *
     * @param c The container.
     * @param count The number of keys.
     */
    static void
    expectKeys(Cont const& c, int count)
    {
        ASSERT_EQ(c.size(), static_cast<std::size_t>(count));
        for (auto i = 0; i < count; ++i)
            EXPECT_EQ(c.count(i), 1u) << i;
    }

    /**
     * Check that each block went back to an allocator that is equal to the one that gave it.
     */
    void
    expectAllFreedByTheirAllocator() const
    {
        EXPECT_EQ(log.mismatches, 0u);
        EXPECT_TRUE(log.live.empty());
    }

    TestClock clock;
    TrackingLog log;
};

TYPED_TEST_SUITE(AgedContainerAllocator, PropagatingTypes);

TYPED_TEST(AgedContainerAllocator, copy_assignment_takes_the_allocator_only_if_it_propagates)
{
    using Allocator = TypeParam::AllocatorType;
    {
        auto target = this->make(kTargetId, kTargetSize);
        auto const source = this->make(kSourceId, kSourceSize);

        target = source;

        EXPECT_EQ(
            target.getAllocator().id,
            Allocator::propagate_on_container_copy_assignment::value ? kSourceId : kTargetId);
        EXPECT_EQ(source.getAllocator().id, kSourceId);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize));
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(source, kSourceSize));

        target.insert(kSourceSize);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize + 1));
    }
    this->expectAllFreedByTheirAllocator();
}

TYPED_TEST(AgedContainerAllocator, move_assignment_takes_the_allocator_only_if_it_propagates)
{
    using Allocator = TypeParam::AllocatorType;
    {
        auto target = this->make(kTargetId, kTargetSize);
        auto source = this->make(kSourceId, kSourceSize);

        target = std::move(source);

        EXPECT_EQ(
            target.getAllocator().id,
            Allocator::propagate_on_container_move_assignment::value ? kSourceId : kTargetId);
        // NOLINTNEXTLINE(bugprone-use-after-move)
        EXPECT_EQ(source.getAllocator().id, kSourceId);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize));
        EXPECT_TRUE(source.empty());

        target.insert(kSourceSize);
        source.insert(0);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize + 1));
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(source, 1));
    }
    this->expectAllFreedByTheirAllocator();
}

TYPED_TEST(AgedContainerAllocator, assignment_with_equal_allocators_keeps_the_allocator)
{
    {
        auto target = this->make(kTargetId, kTargetSize);
        auto const source = this->make(kTargetId, kSourceSize);

        target = source;
        EXPECT_EQ(target.getAllocator().id, kTargetId);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize));

        target = this->make(kTargetId, kTargetSize);
        EXPECT_EQ(target.getAllocator().id, kTargetId);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kTargetSize));
    }
    this->expectAllFreedByTheirAllocator();
}

TYPED_TEST(AgedContainerAllocator, copy_assignment_takes_an_equal_allocator_only_if_it_propagates)
{
    using Allocator = TypeParam::AllocatorType;
    {
        auto target = this->make(kTargetId, kTargetSize, kTargetTag);
        auto const source = this->make(kTargetId, kSourceSize, kSourceTag);
        ASSERT_TRUE(target.getAllocator() == source.getAllocator());

        target = source;

        EXPECT_EQ(
            target.getAllocator().tag,
            Allocator::propagate_on_container_copy_assignment::value ? kSourceTag : kTargetTag);
        EXPECT_EQ(source.getAllocator().tag, kSourceTag);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize));
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(source, kSourceSize));
    }
    this->expectAllFreedByTheirAllocator();
}

TYPED_TEST(AgedContainerAllocator, move_assignment_takes_an_equal_allocator_only_if_it_propagates)
{
    using Allocator = TypeParam::AllocatorType;
    {
        auto target = this->make(kTargetId, kTargetSize, kTargetTag);
        auto source = this->make(kTargetId, kSourceSize, kSourceTag);

        target = std::move(source);

        EXPECT_EQ(
            target.getAllocator().tag,
            Allocator::propagate_on_container_move_assignment::value ? kSourceTag : kTargetTag);
        // NOLINTNEXTLINE(bugprone-use-after-move)
        EXPECT_EQ(source.getAllocator().tag, kSourceTag);
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(target, kSourceSize));
        EXPECT_TRUE(source.empty());
    }
    this->expectAllFreedByTheirAllocator();
}

TYPED_TEST(AgedContainerAllocator, move_assignment_to_itself_keeps_the_elements)
{
    {
        auto c = this->make(kTargetId, kSourceSize);
        auto& self = c;

        c = std::move(self);

        // NOLINTNEXTLINE(bugprone-use-after-move)
        ASSERT_NO_FATAL_FAILURE(this->expectKeys(c, kSourceSize));
        EXPECT_EQ(c.getAllocator().id, kTargetId);
    }
    this->expectAllFreedByTheirAllocator();
}

namespace {

/**
 * A key without a standard layout: its two members do not have the same access.
 */
class MixedAccessKey
{
public:
    /**
     * @param id The identifier of the key.
     */
    explicit MixedAccessKey(int id) : id(id), hash_(std::hash<int>()(id))
    {
    }

    /**
     * @return The hash of the identifier.
     */
    [[nodiscard]] std::size_t
    hash() const
    {
        return hash_;
    }

    /**
     * @param other The key to compare with.
     * @return true if the two keys have the same identifier.
     */
    bool
    operator==(MixedAccessKey const& other) const
    {
        return id == other.id;
    }

    /**
     * @param other The key to compare with.
     * @return true if the identifier of this key is the smaller one.
     */
    bool
    operator<(MixedAccessKey const& other) const
    {
        return id < other.id;
    }

    int id;

private:
    std::size_t hash_;
};

static_assert(!std::is_standard_layout_v<MixedAccessKey>);

/**
 * The hash function of MixedAccessKey.
 */
struct MixedAccessKeyHash
{
    /**
     * @param key The key.
     * @return The hash of the key.
     */
    std::size_t
    operator()(MixedAccessKey const& key) const
    {
        return key.hash();
    }
};

using MixedAccessTypes = ::testing::Types<
    AgedSet<MixedAccessKey>,
    AgedMultiset<MixedAccessKey>,
    AgedMap<MixedAccessKey, Mapped>,
    AgedMultimap<MixedAccessKey, Mapped>,
    AgedUnorderedSet<MixedAccessKey, BaseClock, MixedAccessKeyHash>,
    AgedUnorderedMultiset<MixedAccessKey, BaseClock, MixedAccessKeyHash>,
    AgedUnorderedMap<MixedAccessKey, Mapped, BaseClock, MixedAccessKeyHash>,
    AgedUnorderedMultimap<MixedAccessKey, Mapped, BaseClock, MixedAccessKeyHash>>;

}  // namespace

/**
 * Tests of a container whose elements do not have a standard layout.
 *
 * @tparam Cont The container type, with a MixedAccessKey.
 */
template <class Cont>
struct AgedContainerLayout : ::testing::Test
{
    TestClock clock;
};

TYPED_TEST_SUITE(AgedContainerLayout, MixedAccessTypes, ContainerNames);

TYPED_TEST(AgedContainerLayout, iterator_to_finds_the_element_of_a_value)
{
    constexpr int kKeyCount = 4;
    TypeParam c(this->clock);
    // A container with equal keys gets two elements for each key.
    for (auto round = 0; round < 2; ++round)
    {
        for (auto id = 0; id < kKeyCount; ++id)
        {
            if constexpr (TypeParam::IsMapType::value)
            {
                c.emplace(MixedAccessKey(id), round);
            }
            else
            {
                c.emplace(id);
            }
        }
    }
    auto const expectedSize = TypeParam::IsMultiType::value ? 2 * kKeyCount : kKeyCount;
    ASSERT_EQ(c.size(), static_cast<std::size_t>(expectedSize));

    for (auto iter = c.begin(); iter != c.end(); ++iter)
    {
        EXPECT_TRUE(c.iteratorTo(*iter) == iter);
        EXPECT_TRUE(std::as_const(c).iteratorTo(*iter) == iter);
    }
    auto& chronological = c.chronological;
    for (auto iter = chronological.begin(); iter != chronological.end(); ++iter)
    {
        EXPECT_TRUE(chronological.iteratorTo(*iter) == iter);
        EXPECT_TRUE(std::as_const(chronological).iteratorTo(*iter) == iter);
    }
}

namespace {

/**
 * A lookup key of another type than the key of a set, which counts its conversions to that key.
 */
struct CountedKey
{
    int key;
    // Owned by the test.
    std::size_t* conversions;

    /**
     * @return The key as the key type of a set. Each call adds one to the count.
     */
    operator int() const
    {
        ++*conversions;
        return key;
    }
};

/**
 * A key comparison that takes each type and does not declare that it does.
 */
struct AnyTypeLess
{
    /**
     * @tparam L The type of the first key.
     * @tparam R The type of the second key.
     * @param lhs The first key.
     * @param rhs The second key.
     * @return true if the first key is before the second key.
     */
    template <class L, class R>
    bool
    operator()(L const& lhs, R const& rhs) const
    {
        return static_cast<int>(lhs) < static_cast<int>(rhs);
    }
};

}  // namespace

TEST(AgedOrderedContainer, lookup_converts_a_key_of_another_type_one_time)
{
    constexpr int kKeyCount = 100;
    TestClock clock;
    AgedSet<int, BaseClock, AnyTypeLess> set(clock);
    for (auto key = 0; key < kKeyCount; ++key)
        set.insert(key);
    std::size_t conversions = 0;
    CountedKey const present{.key = kKeyCount / 2, .conversions = &conversions};

    auto const found = set.find(present);
    ASSERT_NE(found, set.end());
    EXPECT_EQ(*found, present.key);
    EXPECT_EQ(conversions, 1u);
    EXPECT_EQ(set.count(present), 1u);
    EXPECT_EQ(conversions, 2u);
    auto const lower = set.lowerBound(present);
    ASSERT_NE(lower, set.end());
    EXPECT_EQ(*lower, present.key);
    EXPECT_EQ(conversions, 3u);
    auto const upper = set.upperBound(present);
    ASSERT_NE(upper, set.end());
    EXPECT_EQ(*upper, present.key + 1);
    EXPECT_EQ(conversions, 4u);
    EXPECT_EQ(set.erase(present), 1u);
    EXPECT_EQ(conversions, 5u);
}

}  // namespace beast
