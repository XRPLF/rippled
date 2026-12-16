#include <xrpl/beast/clock/manual_clock.h>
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
#include <chrono>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace beast {

namespace {

using Key = std::string;
using Mapped = int;
using BaseClock = std::chrono::steady_clock;
using TestClock = ManualClock<BaseClock>;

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
 * Get the elements that the tests put in a container, in the order of their keys.
 *
 * @tparam Cont The container type.
 * @return The elements. The list is valid for the life of the program.
 */
template <class Cont>
std::initializer_list<typename Cont::ValueType> const&
initList()
{
    if constexpr (Cont::IsMapType::value)
    {
        static std::initializer_list<typename Cont::ValueType> const kList{
            {"apple", 1},
            {"banana", 2},
            {"cherry", 3},
            {"grape", 4},
            {"orange", 5},
        };
        return kList;
    }
    else
    {
        static std::initializer_list<typename Cont::ValueType> const kList{
            "apple",
            "banana",
            "cherry",
            "grape",
            "orange",
        };
        return kList;
    }
}

/**
 * Get the key of a set value.
 *
 * @param value The value.
 * @return The key.
 */
Key
keyOf(Key const& value)
{
    return value;
}

/**
 * Get the key of a map value.
 *
 * @tparam First The key type of the pair, which can be const.
 * @param value The value.
 * @return The key.
 */
template <class First>
Key
keyOf(std::pair<First, Mapped> const& value)
{
    return value.first;
}

/**
 * Compares the keys of two values, which can have different value types.
 */
struct SameKey
{
    /**
     * Compare the keys of two values.
     *
     * @param lhs The first value.
     * @param rhs The second value.
     * @return true if the keys are equal.
     */
    bool
    operator()(auto const& lhs, auto const& rhs) const
    {
        return keyOf(lhs) == keyOf(rhs);
    }
};

/**
 * Check the elements of a container and the size of each of its iterator ranges. For an
 * unordered container, also check that each element in a bucket is one of the expected values.
 *
 * @tparam Cont The container type, which can be const.
 * @tparam ExpectedValues The type of the list of expected values.
 * @param c The container.
 * @param expected The expected values.
 */
template <class Cont, class ExpectedValues>
void
expectRanges(Cont& c, ExpectedValues const& expected)
{
    ASSERT_EQ(c.size(), expected.size());

    // An unordered container gives no iteration order.
    Values<Cont> actual(c.begin(), c.end());
    Values<Cont> wanted(expected.begin(), expected.end());
    std::ranges::sort(actual);
    std::ranges::sort(wanted);
    EXPECT_EQ(actual, wanted);

    auto const count = static_cast<std::ptrdiff_t>(expected.size());
    EXPECT_EQ(std::distance(c.begin(), c.end()), count);
    EXPECT_EQ(std::distance(c.cbegin(), c.cend()), count);
    EXPECT_EQ(std::distance(c.chronological.begin(), c.chronological.end()), count);
    EXPECT_EQ(std::distance(c.chronological.cbegin(), c.chronological.cend()), count);
    EXPECT_EQ(std::distance(c.chronological.rbegin(), c.chronological.rend()), count);
    EXPECT_EQ(std::distance(c.chronological.crbegin(), c.chronological.crend()), count);

    if constexpr (Cont::IsUnorderedType::value)
    {
        auto const hash = c.hashFunction();
        auto const keyEq = c.keyEq();
        for (auto i = 0uz; i < c.bucketCount(); ++i)
        {
            auto const last = c.end(i);
            for (auto iter = c.begin(i); iter != last; ++iter)
            {
                auto const key = keyOf(*iter);
                auto const match = std::ranges::find_if(
                    expected, [&key](auto const& value) { return keyOf(value) == key; });
                ASSERT_TRUE(match != expected.end()) << key;
                EXPECT_TRUE(keyEq(key, keyOf(*match))) << key;
                EXPECT_EQ(hash(key), hash(keyOf(*match))) << key;
            }
        }
    }
}

/**
 * Check that a container has the expected values. The checks are those of expectRanges() for
 * the container and for a const reference to it. A map with unique keys must also give each
 * expected value through at() and operator[].
 *
 * @tparam Cont The container type.
 * @tparam ExpectedValues The type of the list of expected values.
 * @param c The container.
 * @param expected The expected values.
 */
template <class Cont, class ExpectedValues>
void
expectContents(Cont& c, ExpectedValues const& expected)
{
    ASSERT_NO_FATAL_FAILURE(expectRanges(c, expected));
    ASSERT_NO_FATAL_FAILURE(expectRanges(std::as_const(c), expected));

    if constexpr (Cont::IsMapType::value && !Cont::IsMultiType::value)
    {
        if (expected.empty())
        {
            EXPECT_TRUE(c.empty());
            EXPECT_EQ(c.size(), 0u);
            return;
        }

        // A missing key must fail here, because operator[] inserts it.
        for (auto const& value : expected)
            ASSERT_NO_THROW(static_cast<void>(c.at(value.first))) << value.first;
        for (auto const& value : expected)
            EXPECT_EQ(c[value.first], value.second) << value.first;
    }
}

/**
 * Construct an ordered container with each combination of a custom comparison and a custom
 * allocator, and check the contents of each.
 *
 * @tparam Cont The container type that gives the kind of elements.
 * @tparam Source The types of the constructor arguments that come before the clock.
 * @param clock The clock of the containers.
 * @param expected The values that each container must have.
 * @param source The constructor arguments that come before the clock.
 */
template <class Cont, class... Source>
void
expectOrderedConstructors(TestClock& clock, Values<Cont> const& expected, Source const&... source)
{
    using Compare = std::less<Key>;
    using Allocator = std::allocator<Value<Cont>>;
    using MyAllocator = TestAllocator<Value<Cont>>;

    {
        Ordered<Cont, Compare, Allocator> c(source..., clock);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Ordered<Cont, TestCompare, Allocator> c(source..., clock, TestCompare(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Ordered<Cont, Compare, MyAllocator> c(source..., clock, MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Ordered<Cont, TestCompare, MyAllocator> c(source..., clock, TestCompare(1), MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
}

/**
 * Construct an unordered container with each combination of a custom hash, a custom key
 * equality and a custom allocator, and check the contents of each.
 *
 * @tparam Cont The container type that gives the kind of elements.
 * @tparam Source The types of the constructor arguments that come before the clock.
 * @param clock The clock of the containers.
 * @param expected The values that each container must have.
 * @param source The constructor arguments that come before the clock.
 */
template <class Cont, class... Source>
void
expectUnorderedConstructors(TestClock& clock, Values<Cont> const& expected, Source const&... source)
{
    using Hash = std::hash<Key>;
    using Equal = std::equal_to<Key>;
    using Allocator = std::allocator<Value<Cont>>;
    using MyAllocator = TestAllocator<Value<Cont>>;

    {
        Unordered<Cont, Hash, Equal, Allocator> c(source..., clock);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, TestHash, Equal, Allocator> c(source..., clock, TestHash(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, Hash, TestEqual, Allocator> c(source..., clock, TestEqual(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, Hash, Equal, MyAllocator> c(source..., clock, MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, TestHash, TestEqual, Allocator> c(
            source..., clock, TestHash(1), TestEqual(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, TestHash, Equal, MyAllocator> c(
            source..., clock, TestHash(1), MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, Hash, TestEqual, MyAllocator> c(
            source..., clock, TestEqual(1), MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
    }
    {
        Unordered<Cont, TestHash, TestEqual, MyAllocator> c(
            source..., clock, TestHash(1), TestEqual(1), MyAllocator(1));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, expected));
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
 * Erase the elements of a range one at a time, and check the result of each erase.
 *
 * An erase invalidates only the iterators to the erased element, so last stays valid.
 *
 * @tparam Cont The container type.
 * @tparam Iter The iterator type, of the container or of its chronological member.
 * @param c The container.
 * @param first The start of the range to erase.
 * @param last The end of the range to erase.
 */
template <class Cont, class Iter>
void
expectEraseEach(Cont& c, Iter first, Iter const last)
{
    auto size = c.size();
    while (first != last)
    {
        auto const next = std::next(first);
        first = c.erase(first);
        ASSERT_TRUE(first == next);
        ASSERT_EQ(c.size(), --size);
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
 * @param c The container, which must have more than 2 elements.
 * @param source The container or its chronological member, which gives begin() and end().
 */
template <class Cont, class Source>
void
expectEraseMiddle(Cont& c, Source const& source)
{
    ASSERT_GT(c.size(), 2u);
    auto const front = *source.begin();
    auto const second = std::next(source.begin());
    auto const back = lastBefore(second, source.end());
    auto const backValue = *back;

    auto const result = c.erase(second, back);

    ASSERT_EQ(c.size(), 2u);
    EXPECT_EQ(front, *source.begin());
    EXPECT_EQ(backValue, *std::next(source.begin()));
    EXPECT_TRUE(result == std::next(source.begin()));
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
    Values<Cont> const values = Values<Cont>(initList<Cont>().begin(), initList<Cont>().end());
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
TYPED_TEST_SUITE(AgedUniqueMapContainer, UniqueMapTypes, ContainerNames);

TYPED_TEST(AgedOrderedAssociativeContainer, constructs_empty)
{
    ASSERT_NO_FATAL_FAILURE(expectOrderedConstructors<TypeParam>(this->clock, Values<TypeParam>{}));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, constructs_empty)
{
    ASSERT_NO_FATAL_FAILURE(
        expectUnorderedConstructors<TypeParam>(this->clock, Values<TypeParam>{}));
}

TYPED_TEST(AgedOrderedAssociativeContainer, constructs_from_a_range)
{
    auto const& v = this->values;
    ASSERT_NO_FATAL_FAILURE(
        expectOrderedConstructors<TypeParam>(this->clock, v, v.begin(), v.end()));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, constructs_from_a_range)
{
    auto const& v = this->values;
    ASSERT_NO_FATAL_FAILURE(
        expectUnorderedConstructors<TypeParam>(this->clock, v, v.begin(), v.end()));
}

TYPED_TEST(AgedOrderedAssociativeContainer, constructs_from_an_initializer_list)
{
    ASSERT_NO_FATAL_FAILURE(
        expectOrderedConstructors<TypeParam>(this->clock, this->values, initList<TypeParam>()));
}

TYPED_TEST(AgedUnorderedAssociativeContainer, constructs_from_an_initializer_list)
{
    ASSERT_NO_FATAL_FAILURE(
        expectUnorderedConstructors<TypeParam>(this->clock, this->values, initList<TypeParam>()));
}

TYPED_TEST(AgedOrderedAssociativeContainer, std_swap_exchanges_the_elements)
{
    auto const& v = this->values;
    TypeParam c1(v.begin(), v.end(), this->clock);
    TypeParam c2(this->clock);

    std::swap(c1, c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
}

TYPED_TEST(AgedAssociativeContainer, copy_gives_an_equal_container)
{
    auto const& v = this->values;

    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(c);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
        EXPECT_TRUE(c == c2);
        EXPECT_FALSE(c != c2);
    }
    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(c, typename TypeParam::AllocatorType());
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
        EXPECT_TRUE(c == c2);
        EXPECT_FALSE(c != c2);
    }
    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(this->clock);
        c2 = c;
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
        EXPECT_TRUE(c == c2);
        EXPECT_FALSE(c != c2);
    }
}

TYPED_TEST(AgedAssociativeContainer, move_keeps_the_elements)
{
    auto const& v = this->values;

    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(std::move(c));
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
    }
    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(std::move(c), typename TypeParam::AllocatorType());
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
    }
    {
        TypeParam c(v.begin(), v.end(), this->clock);
        TypeParam c2(this->clock);
        c2 = std::move(c);
        ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
    }
}

TYPED_TEST(AgedAssociativeContainer, iterator_converts_to_const_iterator)
{
    using Iterator = TypeParam::Iterator;
    using ConstIterator = TypeParam::ConstIterator;

    TypeParam c(this->clock);

    Iterator const iter{c.begin()};
    Iterator const iterCopy{iter};
    EXPECT_TRUE(iter == iterCopy);
    Iterator iterAssigned;
    iterAssigned = iterCopy;
    EXPECT_TRUE(iterCopy == iterAssigned);

    ConstIterator const constIter{c.cbegin()};
    ConstIterator const constIterCopy{constIter};
    EXPECT_TRUE(constIter == constIterCopy);
    ConstIterator constIterAssigned;
    constIterAssigned = constIterCopy;
    EXPECT_TRUE(constIterCopy == constIterAssigned);

    EXPECT_TRUE(iter == constIter);
    EXPECT_TRUE(constIterCopy == iterCopy);

    ConstIterator const fromBegin{c.begin()};
    ConstIterator const fromIter{iter};
    EXPECT_TRUE(fromBegin == fromIter);
    ConstIterator fromAssigned;
    fromAssigned = iterAssigned;
    EXPECT_TRUE(fromAssigned == fromIter);
}

TYPED_TEST(AgedOrderedAssociativeContainer, reverse_iterator_converts_to_const_reverse_iterator)
{
    using ReverseIterator = TypeParam::ReverseIterator;
    using ConstReverseIterator = TypeParam::ConstReverseIterator;

    TypeParam c(this->clock);

    ReverseIterator const iter{c.rbegin()};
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

    ConstReverseIterator const fromBegin{c.rbegin()};
    ConstReverseIterator const fromIter{iter};
    EXPECT_TRUE(fromBegin == fromIter);
    constIterAssigned = iterCopy;
    EXPECT_TRUE(fromIter == constIterAssigned);

    // A reverse iterator has an explicit constructor from a forward iterator.
    ReverseIterator const fromForward{c.begin()};
    ConstReverseIterator const constFromForward{c.begin()};
    EXPECT_TRUE(fromForward == constFromForward);
    ConstReverseIterator const constFromConstForward{c.cbegin()};
    EXPECT_TRUE(constFromForward == constFromConstForward);
}

TYPED_TEST(AgedAssociativeContainer, insert_and_emplace_add_each_value)
{
    auto const& v = this->values;

    {
        TypeParam c(this->clock);
        for (auto const& value : v)
            c.insert(value);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto value : v)
            c.insert(std::move(value));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto const& value : v)
            c.insert(c.cend(), value);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto value : v)
            c.insert(c.cend(), std::move(value));
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto const& value : v)
            c.emplace(value);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto const& value : v)
            c.emplaceHint(c.cend(), value);
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
}

TYPED_TEST(AgedAssociativeContainer, touch_moves_an_element_to_the_end_of_the_age_order)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    EXPECT_TRUE(std::ranges::equal(c.chronological, v, SameKey()));

    for (auto iter = v.crbegin(); iter != v.crend(); ++iter)
    {
        typename TypeParam::Iterator const found = c.find(keyOf(*iter));
        ASSERT_TRUE(found != c.cend());
        c.touch(found);
    }
    EXPECT_TRUE(
        std::equal(
            c.chronological.cbegin(), c.chronological.cend(), v.crbegin(), v.crend(), SameKey()));

    for (auto const& value : v)
    {
        typename TypeParam::ConstIterator const found = c.find(keyOf(value));
        ASSERT_TRUE(found != c.cend());
        c.touch(found);
    }
    EXPECT_TRUE(std::ranges::equal(c.chronological, v, SameKey()));
}

TYPED_TEST(AgedAssociativeContainer, touch_of_a_key_makes_its_elements_the_newest)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    auto const key = keyOf(v.front());
    auto const before = this->clock.now();
    ++this->clock;

    EXPECT_EQ(c.touch(key), 1u);
    EXPECT_EQ(c.touch(Key("missing")), 0u);

    ASSERT_EQ(c.size(), v.size());
    auto const newest = c.chronological.crbegin();
    EXPECT_EQ(keyOf(*newest), key);
    EXPECT_EQ(newest.when(), this->clock.now());
    EXPECT_EQ(c.chronological.cbegin().when(), before);
}

TYPED_TEST(AgedAssociativeContainer, erase_of_a_key_removes_its_elements)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);
    auto const key = keyOf(v.front());
    if constexpr (TypeParam::IsMultiType::value)
        c.insert(v.front());
    auto const count = c.count(key);

    EXPECT_EQ(c.erase(key), count);
    EXPECT_EQ(c.erase(key), 0u);

    Values<TypeParam> const rest(std::next(v.begin()), v.end());
    ASSERT_NO_FATAL_FAILURE(expectContents(c, rest));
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

TYPED_TEST(AgedAssociativeContainer, swap_exchanges_the_elements_and_the_clocks)
{
    auto const& v = this->values;
    TestClock otherClock;
    TypeParam c1(v.begin(), v.end(), this->clock);
    TypeParam c2(otherClock);

    c1.swap(c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c1, Values<TypeParam>{}));
    ASSERT_NO_FATAL_FAILURE(expectContents(c2, v));
    EXPECT_EQ(&c1.clock(), &otherClock);
    EXPECT_EQ(&c2.clock(), &this->clock);

    swap(c1, c2);
    ASSERT_NO_FATAL_FAILURE(expectContents(c1, v));
    EXPECT_GE(c1.maxSize(), c1.size());
}

TYPED_TEST(AgedAssociativeContainer, copy_gets_the_time_of_the_clock_and_move_keeps_the_times)
{
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, this->values);
    auto const oldest = c.chronological.cbegin().when();
    auto const oldestKey = keyOf(*c.chronological.cbegin());
    ++this->clock;

    TypeParam const copy(c);
    for (auto iter = copy.chronological.cbegin(); iter != copy.chronological.cend(); ++iter)
        EXPECT_EQ(iter.when(), this->clock.now());

    TypeParam const moved(std::move(c));
    EXPECT_EQ(moved.chronological.cbegin().when(), oldest);
    EXPECT_EQ(keyOf(*moved.chronological.cbegin()), oldestKey);
}

TYPED_TEST(AgedAssociativeContainer, copy_has_the_age_order_of_the_key_index_of_the_source)
{
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, this->values);

    TypeParam const copy(c);
    EXPECT_TRUE(std::ranges::equal(copy.chronological, c, SameKey()));
    EXPECT_TRUE(std::ranges::equal(copy, c, SameKey()));
}

TYPED_TEST(AgedAssociativeContainer, clear_then_refill_gives_the_age_order_of_the_refill)
{
    auto const& v = this->values;
    TypeParam c(v.begin(), v.end(), this->clock);

    c.clear();
    EXPECT_TRUE(c.empty());
    EXPECT_TRUE(c.begin() == c.end());
    EXPECT_TRUE(c.chronological.begin() == c.chronological.end());

    c.insert(v.crbegin(), v.crend());
    ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    EXPECT_TRUE(
        std::equal(
            c.chronological.cbegin(), c.chronological.cend(), v.crbegin(), v.crend(), SameKey()));
}

TYPED_TEST(AgedUniqueMapContainer, subscript_creates_an_element)
{
    auto const& v = this->values;

    {
        TypeParam c(this->clock);
        for (auto const& value : v)
            c[value.first] = value.second;
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
    {
        TypeParam c(this->clock);
        for (auto value : v)
            c[std::move(value.first)] = value.second;
        ASSERT_NO_FATAL_FAILURE(expectContents(c, v));
    }
}

TYPED_TEST(AgedAssociativeContainer, erase_of_one_element_returns_the_next_iterator)
{
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, this->values);
    ASSERT_GT(c.size(), 4u);

    {
        auto copy = c;
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(copy, copy.cbegin(), copy.cend()));
        EXPECT_TRUE(copy.empty());
    }
    {
        auto copy = c;
        auto& chronological = copy.chronological;
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(copy, chronological.begin(), chronological.end()));
        EXPECT_TRUE(copy.empty());
    }
    {
        auto copy = c;
        ASSERT_GT(copy.size(), 2u);
        ASSERT_NO_FATAL_FAILURE(
            expectEraseEach(copy, std::next(copy.begin()), lastBefore(copy.begin(), copy.end())));
        EXPECT_EQ(copy.size(), 2u);
    }
    {
        auto copy = c;
        ASSERT_GT(copy.size(), 2u);
        auto& chronological = copy.chronological;
        ASSERT_NO_FATAL_FAILURE(expectEraseEach(
            copy,
            std::next(chronological.begin()),
            lastBefore(chronological.begin(), chronological.end())));
        EXPECT_EQ(copy.size(), 2u);
    }
}

TYPED_TEST(AgedAssociativeContainer, erase_of_a_range_keeps_the_elements_outside_the_range)
{
    TypeParam c(this->clock);
    fillInReverseKeyOrder(c, this->clock, this->values);

    {
        auto copy = c;
        ASSERT_NO_FATAL_FAILURE(expectEraseMiddle(copy, copy));
    }
    {
        auto copy = c;
        ASSERT_NO_FATAL_FAILURE(expectEraseMiddle(copy, copy.chronological));
    }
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

}  // namespace beast
