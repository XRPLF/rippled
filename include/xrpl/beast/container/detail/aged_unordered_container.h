#pragma once

#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/beast/container/aged_container.h>
#include <xrpl/beast/container/detail/aged_associative_container.h>
#include <xrpl/beast/container/detail/aged_container_iterator.h>
#include <xrpl/beast/container/detail/empty_base_optimization.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <boost/intrusive/list.hpp>
#include <boost/intrusive/unordered_set.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

/*

TODO

- Add constructor variations that take a bucket count

- Review for noexcept and exception guarantees

- Call the safe version of is_permutation that takes 4 iterators

*/

#ifndef BEAST_NO_CXX14_IS_PERMUTATION
#define BEAST_NO_CXX14_IS_PERMUTATION 1
#endif

namespace beast {
namespace detail {

/**
 * Associative container where each element is also indexed by time.
 *
 * This container mirrors the interface of the standard library unordered
 * associative containers, with the addition that each element is associated
 * with a `when` `time_point` which is obtained from the value of the clock's
 * `now`. The function `touch` updates the time for an element to the current
 * time as reported by the clock.
 *
 * An extra set of iterator types and member functions are provided in the
 * `chronological` memberspace that allow traversal in temporal or reverse
 * temporal order. This container is useful as a building block for caches
 * whose items expire after a certain amount of time. The chronological
 * iterators allow for fully customizable expiration strategies.
 *
 * @see AgedUnorderedSet, AgedUnorderedMultiset
 * @see AgedUnorderedMap, AgedUnorderedMultimap
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock = std::chrono::steady_clock,
    class Hash = std::hash<Key>,
    class KeyEqual = std::equal_to<Key>,
    class Allocator = std::allocator<std::conditional_t<IsMap, std::pair<Key const, T>, Key>>>
class AgedUnorderedContainer
{
public:
    using ClockType = AbstractClock<Clock>;
    using TimePoint = ClockType::time_point;
    using Duration = ClockType::duration;
    using KeyType = Key;
    using MappedType = T;
    using ValueType = std::conditional_t<IsMap, std::pair<Key const, T>, Key>;
    using SizeType = std::size_t;
    using DifferenceType = std::ptrdiff_t;

    // Introspection (for unit tests)
    using IsUnorderedType = std::true_type;
    using IsMultiType = std::integral_constant<bool, IsMulti>;
    using IsMapType = std::integral_constant<bool, IsMap>;

private:
    static Key const&
    extract(ValueType const& value)
    {
        return AgedAssociativeContainerExtractT<IsMap>()(value);
    }

    // VFALCO TODO hoist to remove template argument dependencies
    struct Element : boost::intrusive::unordered_set_base_hook<
                         boost::intrusive::link_mode<boost::intrusive::normal_link>>,
                     boost::intrusive::list_base_hook<
                         boost::intrusive::link_mode<boost::intrusive::normal_link>>
    {
        // Stash types here so the iterator doesn't
        // need to see the container declaration.
        struct Stashed
        {
            explicit Stashed() = default;

            using ValueType = AgedUnorderedContainer::ValueType;
            using TimePoint = AgedUnorderedContainer::TimePoint;
        };

        Element(TimePoint const& when, ValueType const& value) : value(value), when(when)
        {
        }

        Element(TimePoint const& when, ValueType&& value) : value(std::move(value)), when(when)
        {
        }

        template <class... Args>
        Element(TimePoint const& when, Args&&... args)
            requires(std::is_constructible_v<ValueType, Args...>)
            : value(std::forward<Args>(args)...), when(when)
        {
        }

        ValueType value;
        TimePoint when;
    };

    /**
     * Gives the key of an element to the hash table.
     */
    struct KeyOfElement
    {
        // Required by Boost.Intrusive.
        // NOLINTNEXTLINE(readability-identifier-naming)
        using type = Key;

        /**
         * @param element An element of the container.
         * @return The key of the element.
         */
        Key const&
        operator()(Element const& element) const
        {
            return extract(element.value);
        }
    };

    using ListType =
        boost::intrusive::make_list<Element, boost::intrusive::constant_time_size<false>>::type;

    // The hash table holds the only copy of the hash function and of the key equality.
    using ContType = std::conditional_t<
        IsMulti,
        typename boost::intrusive::make_unordered_multiset<
            Element,
            boost::intrusive::constant_time_size<true>,
            boost::intrusive::key_of_value<KeyOfElement>,
            boost::intrusive::hash<Hash>,
            boost::intrusive::equal<KeyEqual>,
            boost::intrusive::cache_begin<true>>::type,
        typename boost::intrusive::make_unordered_set<
            Element,
            boost::intrusive::constant_time_size<true>,
            boost::intrusive::key_of_value<KeyOfElement>,
            boost::intrusive::hash<Hash>,
            boost::intrusive::equal<KeyEqual>,
            boost::intrusive::cache_begin<true>>::type>;

    using BucketType = ContType::bucket_type;
    using BucketTraits = ContType::bucket_traits;

    using ElementAllocator = std::allocator_traits<Allocator>::template rebind_alloc<Element>;

    using ElementAllocatorTraits = std::allocator_traits<ElementAllocator>;

    using BucketAllocator = std::allocator_traits<Allocator>::template rebind_alloc<Element>;

    using BucketAllocatorTraits = std::allocator_traits<BucketAllocator>;

    /**
     * The allocator of the elements and the clock.
     */
    class ConfigT : private beast::detail::EmptyBaseOptimization<ElementAllocator>
    {
    public:
        /**
         * @param clock The clock that gives the time of each new element.
         */
        explicit ConfigT(ClockType& clock) : clock(clock)
        {
        }

        /**
         * @param clock The clock that gives the time of each new element.
         * @param alloc The allocator, which converts to the allocator of the elements.
         */
        ConfigT(ClockType& clock, Allocator const& alloc)
            : beast::detail::EmptyBaseOptimization<ElementAllocator>(alloc), clock(clock)
        {
        }

        /**
         * @param other The configuration to move from.
         */
        ConfigT(ConfigT&& other)
            : beast::detail::EmptyBaseOptimization<ElementAllocator>(std::move(other.alloc()))
            , clock(other.clock)
        {
        }

        /**
         * @param other The configuration to copy.
         * @return This configuration.
         */
        ConfigT&
        operator=(ConfigT const& other)
        {
            alloc() = other.alloc();
            clock = other.clock;
            return *this;
        }

        /**
         * @param other The configuration to move from.
         * @return This configuration.
         */
        ConfigT&
        operator=(ConfigT&& other)
        {
            alloc() = std::move(other.alloc());
            clock = other.clock;
            return *this;
        }

        /**
         * @return The allocator of the elements.
         */
        ElementAllocator&
        alloc()
        {
            return beast::detail::EmptyBaseOptimization<ElementAllocator>::member();
        }

        /**
         * @return The allocator of the elements.
         */
        [[nodiscard]] ElementAllocator const&
        alloc() const
        {
            return beast::detail::EmptyBaseOptimization<ElementAllocator>::member();
        }

        std::reference_wrapper<ClockType> clock;
    };

    /**
     * The hash table together with the state that must agree with it: the bucket array (which
     * the hash table does not own), the hash function, the key equality and the maximum load
     * factor.
     *
     * Each function keeps them consistent, and the table has at least one bucket at all times.
     * The elements belong to the container, which links them into the table and removes them
     * from it.
     *
     * The hash table copies the hash function and the key equality in each lookup, so a copy of
     * them must be cheap. A copy of them may throw. A swap of them must not throw. A call of them
     * must not throw: a rehash that fails in the middle removes elements from the hash table that
     * the container still has in its age list.
     */
    class Table
    {
        // A swap that throws after a part of the exchange leaves two tables that mix the state
        // of both.
        static_assert(
            std::is_nothrow_swappable_v<Hash> && std::is_nothrow_swappable_v<KeyEqual>,
            "The swap of the hash function and of the key equality must not throw.");

        using VecType = std::vector<
            BucketType,
            typename std::allocator_traits<Allocator>::template rebind_alloc<BucketType>>;

        // Whether the hash function and the key equality accept a key of another type.
        static constexpr bool kIsTransparent = requires {
            typename Hash::is_transparent;
            typename KeyEqual::is_transparent;
        };

        float maxLoadFactor_ = 1.f;
        // The hash table refers to the buckets, so the buckets must exist for longer.
        VecType vec_;
        ContType cont_;

        /**
         * The type in which the hash function and the key equality receive a lookup key.
         *
         * @tparam K The type of the lookup key.
         */
        template <class K>
        using LookupKey = std::conditional_t<kIsTransparent, K, Key>;

        /**
         * @param bucketCount A number of buckets, not 0.
         * @return The average number of elements for each bucket, if the table had that number
         *         of buckets.
         */
        [[nodiscard]] float
        loadFactor(SizeType bucketCount) const noexcept
        {
            return cont_.size() / static_cast<float>(bucketCount);
        }

        /**
         * @return A number of buckets, not 0, that holds the elements at or below the maximum
         *         load factor.
         */
        [[nodiscard]] SizeType
        minBucketCount() const noexcept
        {
            auto count = std::max(
                SizeType(1), static_cast<SizeType>(std::ceil(cont_.size() / maxLoadFactor_)));
            // The division can round down.
            while (loadFactor(count) > maxLoadFactor_)
                ++count;
            return count;
        }

    public:
        using Iterator = ContType::iterator;
        using LocalIterator = ContType::local_iterator;
        using CommitData = ContType::insert_commit_data;

        /**
         * Make an empty table.
         *
         * @param alloc The allocator of the buckets.
         * @param hash The hash function.
         * @param keyEqual The key equality.
         */
        Table(VecType::allocator_type const& alloc, Hash const& hash, KeyEqual const& keyEqual)
            : vec_(ContType::suggested_upper_bucket_count(0), alloc)
            , cont_(BucketTraits(vec_.data(), vec_.size()), hash, keyEqual)
        {
        }

        Table(Table const&) = delete;
        Table&
        operator=(Table const&) = delete;

        /**
         * Take the elements, the buckets and the maximum load factor of another table.
         *
         * The other table becomes an empty table with new buckets and with a copy of the hash
         * function and of the key equality. The other table does not change if the allocation
         * of the buckets or one of the copies throws.
         *
         * @param other The table to move from.
         */
        Table(Table&& other)
            : Table(other.vec_.get_allocator(), other.cont_.hash_function(), other.cont_.key_eq())
        {
            swap(other);
        }

        Table&
        operator=(Table&&) = delete;

        /**
         * Exchange the elements, the buckets, the hash function, the key equality and the
         * maximum load factor with another table.
         *
         * @param other The table to exchange with.
         */
        void
        swap(Table& other) noexcept
        {
            std::swap(maxLoadFactor_, other.maxLoadFactor_);
            vec_.swap(other.vec_);
            cont_.swap(other.cont_);
        }

        /**
         * Give the empty table new buckets, the hash function and the key equality of another
         * table, and a maximum load factor of 1.
         *
         * The table does not change if this function throws.
         *
         * @param alloc The allocator of the new buckets.
         * @param source The table that gives the hash function and the key equality.
         */
        void
        reset(VecType::allocator_type const& alloc, Table const& source)
        {
            XRPL_ASSERT(
                cont_.empty(), "beast::detail::AgedUnorderedContainer::Table::reset : empty table");
            VecType fresh(ContType::suggested_upper_bucket_count(0), alloc);
            {
                ContType cont(
                    BucketTraits(fresh.data(), fresh.size()),
                    source.cont_.hash_function(),
                    source.cont_.key_eq());
                cont_.swap(cont);
            }
            // A move construction keeps the address of the buckets and cannot throw.
            std::destroy_at(&vec_);
            std::construct_at(&vec_, std::move(fresh));
            maxLoadFactor_ = 1.f;
        }

        /**
         * @return A copy of the hash function.
         */
        [[nodiscard]] Hash
        hashFunction() const
        {
            return cont_.hash_function();
        }

        /**
         * @return A copy of the key equality.
         */
        [[nodiscard]] KeyEqual
        keyEq() const
        {
            return cont_.key_eq();
        }

        /**
         * @return Whether the table has no elements.
         */
        [[nodiscard]] bool
        empty() const noexcept
        {
            return cont_.empty();
        }

        /**
         * @return The number of elements.
         */
        [[nodiscard]] SizeType
        size() const noexcept
        {
            return cont_.size();
        }

        /**
         * @return The first element, or end() if the table is empty.
         */
        [[nodiscard]] Iterator
        begin() const
        {
            return cont_.begin().unconst();
        }

        /**
         * @return The position after the last element.
         */
        [[nodiscard]] Iterator
        end() const
        {
            return cont_.end().unconst();
        }

        /**
         * @param element An element of the table.
         * @return The position of the element.
         */
        [[nodiscard]] Iterator
        iteratorTo(Element const& element) const
        {
            return cont_.iterator_to(element).unconst();
        }

        /**
         * @tparam K A type that converts to Key, or any type that the hash function and the key
         *           equality accept if both declare `is_transparent`.
         * @param key The key to find.
         * @return The number of elements with the key.
         */
        template <class K>
        [[nodiscard]] SizeType
        count(K const& key) const
        {
            LookupKey<K> const& lookupKey = key;
            return cont_.count(lookupKey, cont_.hash_function(), cont_.key_eq());
        }

        /**
         * @tparam K A type that converts to Key, or any type that the hash function and the key
         *           equality accept if both declare `is_transparent`.
         * @param key The key to find.
         * @return An element with the key, or end() if there is none.
         */
        template <class K>
        [[nodiscard]] Iterator
        find(K const& key) const
        {
            LookupKey<K> const& lookupKey = key;
            return cont_.find(lookupKey, cont_.hash_function(), cont_.key_eq()).unconst();
        }

        /**
         * @tparam K A type that converts to Key, or any type that the hash function and the key
         *           equality accept if both declare `is_transparent`.
         * @param key The key to find.
         * @return The range of the elements with the key.
         */
        template <class K>
        [[nodiscard]] std::pair<Iterator, Iterator>
        equalRange(K const& key) const
        {
            LookupKey<K> const& lookupKey = key;
            auto const range(cont_.equal_range(lookupKey, cont_.hash_function(), cont_.key_eq()));
            return std::make_pair(range.first.unconst(), range.second.unconst());
        }

        /**
         * Find where a new element with a key goes, in a table of unique keys.
         *
         * @param key The key of the new element.
         * @param data Receives the position for insertCommit.
         * @return The element with the key and false, or an unspecified position and true if
         *         the table has no element with the key.
         */
        std::pair<Iterator, bool>
        insertCheck(Key const& key, CommitData& data)
        {
            return cont_.insert_check(key, data);
        }

        /**
         * Link an element into the table at a position that insertCheck gave.
         *
         * The table must not change between the two calls.
         *
         * @param element The new element.
         * @param data The position from insertCheck for the key of the element.
         * @return The position of the element.
         */
        Iterator
        insertCommit(Element& element, CommitData const& data)
        {
            return cont_.insert_commit(element, data);
        }

        /**
         * Link an element into the table.
         *
         * @param element The new element.
         * @return The result of the insertion of the Boost.Intrusive container: the position of
         *         the element, and for unique keys also whether the table took the element.
         */
        auto
        insert(Element& element)
        {
            return cont_.insert(element);
        }

        /**
         * Remove an element from the table. The element stays alive.
         *
         * @param element An element of the table.
         */
        void
        erase(Element const& element)
        {
            cont_.erase(cont_.iterator_to(element));
        }

        /**
         * Remove every element from the table. The elements stay alive and the buckets stay.
         */
        void
        clear() noexcept
        {
            cont_.clear();
        }

        /**
         * @param n The index of a bucket.
         * @return The first element of the bucket, or end(n) if the bucket is empty.
         */
        [[nodiscard]] LocalIterator
        begin(SizeType n) const
        {
            // The const iterators of the container hold the mutable iterator of the table.
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
            return const_cast<ContType&>(cont_).begin(n);
        }

        /**
         * @param n The index of a bucket.
         * @return The position after the last element of the bucket.
         */
        [[nodiscard]] LocalIterator
        end(SizeType n) const
        {
            // The const iterators of the container hold the mutable iterator of the table.
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
            return const_cast<ContType&>(cont_).end(n);
        }

        /**
         * @return The number of buckets, which is never 0.
         */
        [[nodiscard]] SizeType
        bucketCount() const noexcept
        {
            return cont_.bucket_count();
        }

        /**
         * @return The largest possible number of buckets.
         */
        [[nodiscard]] SizeType
        maxBucketCount() const
        {
            return vec_.max_size();
        }

        /**
         * @param n The index of a bucket.
         * @return The number of elements in the bucket.
         */
        [[nodiscard]] SizeType
        bucketSize(SizeType n) const
        {
            return cont_.bucket_size(n);
        }

        /**
         * @param key A key.
         * @return The index of the bucket for the key.
         */
        [[nodiscard]] SizeType
        bucket(Key const& key) const
        {
            return cont_.bucket(key);
        }

        /**
         * @return The average number of elements for each bucket.
         */
        [[nodiscard]] float
        loadFactor() const noexcept
        {
            return loadFactor(cont_.bucket_count());
        }

        /**
         * @return The maximum load factor.
         */
        [[nodiscard]] float
        maxLoadFactor() const noexcept
        {
            return maxLoadFactor_;
        }

        /**
         * Raise the maximum load factor. A value below the current one has no effect.
         *
         * @param value The new maximum load factor.
         */
        void
        setMaxLoadFactor(float value) noexcept
        {
            // With this order of the arguments, a value that is not a number has no effect.
            maxLoadFactor_ = std::max(maxLoadFactor_, value);
        }

        /**
         * Change the number of buckets.
         *
         * The table keeps its buckets if this function throws.
         *
         * @param count The new number of buckets. The table uses a larger number if this one is
         *              0 or puts the table above its maximum load factor.
         */
        void
        rehash(SizeType count)
        {
            count = std::max(count, minBucketCount());
            SizeType const size(vec_.size());
            if (count == size)
                return;
            if (count > vec_.capacity())
            {
                // The table keeps its buckets if the allocation throws.
                VecType vec(vec_.get_allocator());
                vec.resize(count);
                cont_.rehash(BucketTraits(vec.data(), vec.size()));
                // A swap keeps the address of the buckets.
                std::swap(vec_, vec);
                return;
            }
            // Rehash in place.
            if (count > size)
            {
                // This should not reallocate since
                // we checked capacity earlier.
                vec_.resize(count);
                cont_.rehash(BucketTraits(vec_.data(), count));
                return;
            }
            // Resize must happen after rehash otherwise
            // we might destroy non-empty buckets.
            cont_.rehash(BucketTraits(vec_.data(), count));
            vec_.resize(count);
        }

        /**
         * Change the number of buckets to the number that the hash table suggests for a number
         * of elements.
         *
         * @param n The number of elements.
         */
        void
        resize(SizeType n)
        {
            rehash(ContType::suggested_upper_bucket_count(n));
        }
    };

    template <class... Args>
    Element*
    newElement(Args&&... args)
    {
        struct Deleter
        {
            std::reference_wrapper<ElementAllocator> a;
            Deleter(ElementAllocator& a) : a(a)
            {
            }

            void
            operator()(Element* p)
            {
                ElementAllocatorTraits::deallocate(a.get(), p, 1);
            }
        };

        std::unique_ptr<Element, Deleter> p(
            ElementAllocatorTraits::allocate(config_.alloc(), 1), Deleter(config_.alloc()));
        ElementAllocatorTraits::construct(
            config_.alloc(), p.get(), clock().now(), std::forward<Args>(args)...);
        return p.release();
    }

    void
    deleteElement(Element const* p)
    {
        ElementAllocatorTraits::destroy(config_.alloc(), p);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        ElementAllocatorTraits::deallocate(config_.alloc(), const_cast<Element*>(p), 1);
    }

    /**
     * Destroys an element that is in neither the age list nor the table.
     */
    struct ElementDeleter
    {
        AgedUnorderedContainer* container;

        /**
         * @param p The element.
         */
        void
        operator()(Element* p) const
        {
            container->deleteElement(p);
        }
    };

    using ElementPtr = std::unique_ptr<Element, ElementDeleter>;

    /**
     * Make an element that is destroyed again unless the caller releases it. The caller
     * releases the element when the table has it, because a lookup in the table can throw.
     *
     * @tparam Args The types of the constructor arguments of the value.
     * @param args The constructor arguments of the value.
     * @return The owner of the new element.
     */
    template <class... Args>
    ElementPtr
    newOwnedElement(Args&&... args)
    {
        return ElementPtr(newElement(std::forward<Args>(args)...), ElementDeleter{this});
    }

    /**
     * Remove an element from the age list and from the table, and destroy it.
     *
     * @param p The element.
     */
    void
    unlinkAndDeleteElement(Element const* p)
    {
        chronological.list_.erase(chronological.list_.iterator_to(*p));
        table_.erase(*p);
        deleteElement(p);
    }

public:
    using Hasher = Hash;
    // Named KeyEq, not KeyEqual: the latter is this template's own parameter,
    // and redeclaring a template parameter in its scope is ill-formed.
    using KeyEq = KeyEqual;
    using AllocatorType = Allocator;
    using Reference = ValueType&;
    using ConstReference = ValueType const&;
    using Pointer = std::allocator_traits<Allocator>::pointer;
    using ConstPointer = std::allocator_traits<Allocator>::const_pointer;

    // A set iterator (IsMap==false) is always const
    // because the elements of a set are immutable.
    using Iterator = beast::detail::AgedContainerIterator<!IsMap, typename ContType::iterator>;
    using ConstIterator = beast::detail::AgedContainerIterator<true, typename ContType::iterator>;

    using LocalIterator =
        beast::detail::AgedContainerIterator<!IsMap, typename ContType::local_iterator>;
    using ConstLocalIterator =
        beast::detail::AgedContainerIterator<true, typename ContType::local_iterator>;

    //--------------------------------------------------------------------------
    //
    // Chronological ordered iterators
    //
    // "Memberspace"
    // http://accu.org/index.php/journals/1527
    //
    //--------------------------------------------------------------------------

    class ChronologicalT
    {
    public:
        // A set iterator (IsMap==false) is always const
        // because the elements of a set are immutable.
        using Iterator = beast::detail::AgedContainerIterator<!IsMap, typename ListType::iterator>;
        using ConstIterator =
            beast::detail::AgedContainerIterator<true, typename ListType::iterator>;
        using ReverseIterator =
            beast::detail::AgedContainerIterator<!IsMap, typename ListType::reverse_iterator>;
        using ConstReverseIterator =
            beast::detail::AgedContainerIterator<true, typename ListType::reverse_iterator>;

        Iterator
        begin()
        {
            return Iterator(list_.begin());
        }

        ConstIterator
        begin() const
        {
            return ConstIterator(list_.begin());
        }

        ConstIterator
        cbegin() const
        {
            return ConstIterator(list_.begin());
        }

        Iterator
        end()
        {
            return Iterator(list_.end());
        }

        ConstIterator
        end() const
        {
            return ConstIterator(list_.end());
        }

        ConstIterator
        cend() const
        {
            return ConstIterator(list_.end());
        }

        ReverseIterator
        rbegin()
        {
            return ReverseIterator(list_.rbegin());
        }

        ConstReverseIterator
        rbegin() const
        {
            return ConstReverseIterator(list_.rbegin());
        }

        ConstReverseIterator
        crbegin() const
        {
            return ConstReverseIterator(list_.rbegin());
        }

        ReverseIterator
        rend()
        {
            return ReverseIterator(list_.rend());
        }

        ConstReverseIterator
        rend() const
        {
            return ConstReverseIterator(list_.rend());
        }

        ConstReverseIterator
        crend() const
        {
            return ConstReverseIterator(list_.rend());
        }

        Iterator
        iteratorTo(ValueType& value)
        {
            static_assert(std::is_standard_layout_v<Element>, "must be standard layout");
            return list_.iterator_to(*reinterpret_cast<Element*>(
                reinterpret_cast<uint8_t*>(&value) -
                ((std::size_t)std::addressof(((Element*)0)->member))));
        }

        ConstIterator
        iteratorTo(ValueType const& value) const
        {
            static_assert(std::is_standard_layout_v<Element>, "must be standard layout");
            return list_.iterator_to(*reinterpret_cast<Element const*>(
                reinterpret_cast<uint8_t const*>(&value) -
                ((std::size_t)std::addressof(((Element*)0)->member))));
        }

        ChronologicalT(ChronologicalT const&) = delete;
        ChronologicalT(ChronologicalT&&) = delete;
        ChronologicalT() = default;

    private:
        friend class AgedUnorderedContainer;
        ListType mutable list_;
    } chronological;

    //--------------------------------------------------------------------------
    //
    // Construction
    //
    //--------------------------------------------------------------------------

    AgedUnorderedContainer() = delete;

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     */
    explicit AgedUnorderedContainer(ClockType& clock);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     */
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(ClockType& clock, Allocator const& alloc);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, KeyEqual const& keyEq);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, Allocator const& alloc);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq, Allocator const& alloc);

    /**
     * Make an empty container.
     *
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     */
    template <class InputIt>
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     */
    template <class InputIt>
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, Hash const& hash);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     */
    template <class InputIt>
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, KeyEqual const& keyEq);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param alloc The allocator of the elements and of the buckets.
     */
    template <class InputIt>
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     */
    template <class InputIt>
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    template <class InputIt>
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    template <class InputIt>
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        KeyEqual const& keyEq,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a range.
     *
     * @tparam InputIt The type of the iterators of the range.
     * @param first The first element of the range.
     * @param last The position after the last element of the range.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    template <class InputIt>
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of another container.
     *
     * @param other The container to copy.
     */
    AgedUnorderedContainer(AgedUnorderedContainer const& other);

    /**
     * Make a container with copies of the elements of another container.
     *
     * @param other The container to copy.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(AgedUnorderedContainer const& other, Allocator const& alloc);

    /**
     * Make a container with the elements, the buckets and the maximum load factor of another
     * container, which becomes an empty container that works.
     *
     * @param other The container to move from. It does not change if this constructor throws.
     */
    AgedUnorderedContainer(AgedUnorderedContainer&& other);

    /**
     * Make a container with copies of the elements of another container, which becomes empty.
     *
     * @param other The container to move from. It does not change if this constructor throws.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
        AgedUnorderedContainer&& other,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     */
    AgedUnorderedContainer(std::initializer_list<ValueType> init, ClockType& clock);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        KeyEqual const& keyEq);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        KeyEqual const& keyEq,
        Allocator const& alloc);

    /**
     * Make a container with copies of the elements of a list.
     *
     * @param init The values to copy.
     * @param clock The clock that gives the time of each new element.
     * @param hash The hash function, which the container copies.
     * @param keyEq The key equality, which the container copies.
     * @param alloc The allocator of the elements and of the buckets.
     */
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc);

    ~AgedUnorderedContainer();

    /**
     * Replace the elements with copies of the elements of another container, and take a copy
     * of its hash function, key equality, allocator and clock.
     *
     * The maximum load factor becomes 1.
     *
     * @param other The container to copy from.
     * @return This container.
     */
    AgedUnorderedContainer&
    operator=(AgedUnorderedContainer const& other);

    /**
     * Replace the elements with copies of the elements of another container, which becomes
     * empty, and take its hash function, key equality, allocator and clock.
     *
     * The maximum load factor becomes 1.
     *
     * @param other The container to move from. It does not change if this function throws.
     * @return This container.
     */
    AgedUnorderedContainer&
    operator=(AgedUnorderedContainer&& other);

    AgedUnorderedContainer&
    operator=(std::initializer_list<ValueType> init);

    AllocatorType
    getAllocator() const
    {
        return config_.alloc();
    }

    ClockType&
    clock()
    {
        return config_.clock;
    }

    ClockType const&
    clock() const
    {
        return config_.clock;
    }

    //--------------------------------------------------------------------------
    //
    // Element access (maps)
    //
    //--------------------------------------------------------------------------

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param k The key to find.
     * @return The mapped value of the element with the key.
     * @throws std::out_of_range If no element has the key.
     */
    template <class K, bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    std::conditional_t<IsMap, T, void*>&
    at(K const& k)
        requires(MaybeMap && !MaybeMulti);

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param k The key to find.
     * @return The mapped value of the element with the key.
     * @throws std::out_of_range If no element has the key.
     */
    template <class K, bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    std::conditional<IsMap, T, void*>::type const&
    at(K const& k) const
        requires(MaybeMap && !MaybeMulti);

    /**
     * Find the element with a key, or insert one with a default mapped value.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param key The key to find or to insert.
     * @return The mapped value of the element with the key.
     */
    template <bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    std::conditional_t<IsMap, T, void*>&
    operator[](Key const& key)
        requires(MaybeMap && !MaybeMulti);

    /**
     * Find the element with a key, or insert one with a default mapped value.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param key The key to find or to insert.
     * @return The mapped value of the element with the key.
     */
    template <bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    std::conditional_t<IsMap, T, void*>&
    operator[](Key&& key)
        requires(MaybeMap && !MaybeMulti);

    //--------------------------------------------------------------------------
    //
    // Iterators
    //
    //--------------------------------------------------------------------------

    /**
     * @return The first element, or end() if the container is empty.
     */
    Iterator
    begin()
    {
        return Iterator(table_.begin());
    }

    /**
     * @return The first element, or end() if the container is empty.
     */
    ConstIterator
    begin() const
    {
        return ConstIterator(table_.begin());
    }

    /**
     * @return The first element, or end() if the container is empty.
     */
    ConstIterator
    cbegin() const
    {
        return ConstIterator(table_.begin());
    }

    /**
     * @return The position after the last element.
     */
    Iterator
    end()
    {
        return Iterator(table_.end());
    }

    /**
     * @return The position after the last element.
     */
    ConstIterator
    end() const
    {
        return ConstIterator(table_.end());
    }

    /**
     * @return The position after the last element.
     */
    ConstIterator
    cend() const
    {
        return ConstIterator(table_.end());
    }

    /**
     * @param value The value of an element of the container.
     * @return The position of the element.
     */
    Iterator
    iteratorTo(ValueType& value)
    {
        static_assert(std::is_standard_layout_v<Element>, "must be standard layout");
        return table_.iteratorTo(*reinterpret_cast<Element*>(
            reinterpret_cast<uint8_t*>(&value) -
            ((std::size_t)std::addressof(((Element*)0)->member))));
    }

    /**
     * @param value The value of an element of the container.
     * @return The position of the element.
     */
    ConstIterator
    iteratorTo(ValueType const& value) const
    {
        static_assert(std::is_standard_layout_v<Element>, "must be standard layout");
        return table_.iteratorTo(*reinterpret_cast<Element const*>(
            reinterpret_cast<uint8_t const*>(&value) -
            ((std::size_t)std::addressof(((Element*)0)->member))));
    }

    //--------------------------------------------------------------------------
    //
    // Capacity
    //
    //--------------------------------------------------------------------------

    /**
     * @return Whether the container has no elements.
     */
    bool
    empty() const noexcept
    {
        return table_.empty();
    }

    /**
     * @return The number of elements.
     */
    SizeType
    size() const noexcept
    {
        return table_.size();
    }

    SizeType
    maxSize() const noexcept
    {
        return config_.max_size();
    }

    //--------------------------------------------------------------------------
    //
    // Modifiers
    //
    //--------------------------------------------------------------------------

    /**
     * Remove every element. The buckets stay.
     */
    void
    clear();

    // map, set
    /**
     * Insert a copy of a value, unless an element has its key.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @param value The value to copy.
     * @return The position of the element with the key, and whether the insertion took place.
     */
    template <bool MaybeMulti = IsMulti>
    auto
    insert(ValueType const& value) -> std::pair<Iterator, bool>
        requires(!MaybeMulti);

    // multimap, multiset
    /**
     * Insert a copy of a value.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @param value The value to copy.
     * @return The position of the new element.
     */
    template <bool MaybeMulti = IsMulti>
    auto
    insert(ValueType const& value) -> Iterator
        requires MaybeMulti;

    /**
     * Insert a value, unless an element has its key.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param value The value to move from.
     * @return The position of the element with the key, and whether the insertion took place.
     */
    template <bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    auto
    insert(ValueType&& value) -> std::pair<Iterator, bool>
        requires(!MaybeMulti && !MaybeMap);

    /**
     * Insert a value.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam MaybeMap Whether the container is a map.
     * @param value The value to move from.
     * @return The position of the new element.
     */
    template <bool MaybeMulti = IsMulti, bool MaybeMap = IsMap>
    auto
    insert(ValueType&& value) -> Iterator
        requires(MaybeMulti && !MaybeMap);

    // map, set
    template <bool MaybeMulti = IsMulti>
    Iterator
    insert(ConstIterator /*hint*/, ValueType const& value)
        requires(!MaybeMulti)
    {
        // Hint is ignored but we provide the interface so
        // callers may use ordered and unordered interchangeably.
        return insert(value).first;
    }

    // multimap, multiset
    template <bool MaybeMulti = IsMulti>
    Iterator
    insert(ConstIterator /*hint*/, ValueType const& value)
        requires MaybeMulti
    {
        // VFALCO TODO The hint could be used to let
        //             the client order equal ranges
        return insert(value);
    }

    // map, set
    template <bool MaybeMulti = IsMulti>
    Iterator
    insert(ConstIterator /*hint*/, ValueType&& value)
        requires(!MaybeMulti)
    {
        // Hint is ignored but we provide the interface so
        // callers may use ordered and unordered interchangeably.
        return insert(std::move(value)).first;
    }

    // multimap, multiset
    template <bool MaybeMulti = IsMulti>
    Iterator
    insert(ConstIterator /*hint*/, ValueType&& value)
        requires MaybeMulti
    {
        // VFALCO TODO The hint could be used to let
        //             the client order equal ranges
        return insert(std::move(value));
    }

    // map, multimap
    template <class P, bool MaybeMap = IsMap>
    std::conditional_t<IsMulti, Iterator, std::pair<Iterator, bool>>
    insert(P&& value)
        requires(MaybeMap && std::is_constructible_v<ValueType, P&&>)
    {
        return emplace(std::forward<P>(value));
    }

    // map, multimap
    template <class P, bool MaybeMap = IsMap>
    std::conditional_t<IsMulti, Iterator, std::pair<Iterator, bool>>
    insert(ConstIterator hint, P&& value)
        requires(MaybeMap && std::is_constructible_v<ValueType, P&&>)
    {
        return emplaceHint(hint, std::forward<P>(value));
    }

    template <class InputIt>
    void
    insert(InputIt first, InputIt last)
    {
        insert(first, last, typename std::iterator_traits<InputIt>::iterator_category());
    }

    void
    insert(std::initializer_list<ValueType> init)
    {
        insert(init.begin(), init.end());
    }

    // set, map
    /**
     * Make a value from arguments and insert it, unless an element has its key.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam Args The types of the arguments.
     * @param args The arguments for the constructor of the value.
     * @return The position of the element with the key, and whether the insertion took place.
     */
    template <bool MaybeMulti = IsMulti, class... Args>
    auto
    emplace(Args&&... args) -> std::pair<Iterator, bool>
        requires(!MaybeMulti);

    // multiset, multimap
    /**
     * Make a value from arguments and insert it.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam Args The types of the arguments.
     * @param args The arguments for the constructor of the value.
     * @return The position of the new element.
     */
    template <bool MaybeMulti = IsMulti, class... Args>
    auto
    emplace(Args&&... args) -> Iterator
        requires MaybeMulti;

    // set, map
    /**
     * Make a value from arguments and insert it, unless an element has its key.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @tparam Args The types of the arguments.
     * @param args The arguments for the constructor of the value.
     * @return The position of the element with the key, and whether the insertion took place.
     */
    template <bool MaybeMulti = IsMulti, class... Args>
    auto
    emplaceHint(ConstIterator /*hint*/, Args&&... args) -> std::pair<Iterator, bool>
        requires(!MaybeMulti);

    // multiset, multimap
    template <bool MaybeMulti = IsMulti, class... Args>
    Iterator
    emplaceHint(ConstIterator /*hint*/, Args&&... args)
        requires MaybeMulti
    {
        // VFALCO TODO The hint could be used for multi, to let
        //             the client order equal ranges
        return emplace<MaybeMulti>(std::forward<Args>(args)...);
    }

    template <bool IsConst, class OtherIterator>
    beast::detail::AgedContainerIterator<false, OtherIterator>
    erase(beast::detail::AgedContainerIterator<IsConst, OtherIterator> pos);

    template <bool IsConst, class OtherIterator>
    beast::detail::AgedContainerIterator<false, OtherIterator>
    erase(
        beast::detail::AgedContainerIterator<IsConst, OtherIterator> first,
        beast::detail::AgedContainerIterator<IsConst, OtherIterator> last);

    /**
     * Remove each element with a key.
     *
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key of the elements to remove.
     * @return The number of removed elements.
     */
    template <class K>
    auto
    erase(K const& k) -> SizeType;

    /**
     * Exchange the elements, the buckets, the hash function, the key equality, the maximum load
     * factor and the clock with another container, and the allocator if it propagates on a
     * swap.
     *
     * @param other The container to exchange with.
     */
    void
    swap(AgedUnorderedContainer& other) noexcept;

    template <bool IsConst, class OtherIterator>
    void
    touch(beast::detail::AgedContainerIterator<IsConst, OtherIterator> pos)
    {
        touch(pos, clock().now());
    }

    template <class K>
    auto
    touch(K const& k) -> SizeType;

    //--------------------------------------------------------------------------
    //
    // Lookup
    //
    //--------------------------------------------------------------------------

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key to find.
     * @return The number of elements with the key.
     */
    template <class K>
    SizeType
    count(K const& k) const
    {
        return table_.count(k);
    }

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key to find.
     * @return An element with the key, or end() if there is none.
     */
    template <class K>
    Iterator
    find(K const& k)
    {
        return Iterator(table_.find(k));
    }

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key to find.
     * @return An element with the key, or end() if there is none.
     */
    template <class K>
    ConstIterator
    find(K const& k) const
    {
        return ConstIterator(table_.find(k));
    }

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key to find.
     * @return The range of the elements with the key.
     */
    template <class K>
    std::pair<Iterator, Iterator>
    equalRange(K const& k)
    {
        auto const r(table_.equalRange(k));
        return std::make_pair(Iterator(r.first), Iterator(r.second));
    }

    /**
     * @tparam K A type that converts to the key type, or any type that the hash function and
     *           the key equality accept if both declare `is_transparent`.
     * @param k The key to find.
     * @return The range of the elements with the key.
     */
    template <class K>
    std::pair<ConstIterator, ConstIterator>
    equalRange(K const& k) const
    {
        auto const r(table_.equalRange(k));
        return std::make_pair(ConstIterator(r.first), ConstIterator(r.second));
    }

    //--------------------------------------------------------------------------
    //
    // Bucket interface
    //
    //--------------------------------------------------------------------------

    /**
     * @param n The index of a bucket.
     * @return The first element of the bucket, or end(n) if the bucket is empty.
     */
    LocalIterator
    begin(SizeType n)
    {
        return LocalIterator(table_.begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The first element of the bucket, or end(n) if the bucket is empty.
     */
    ConstLocalIterator
    begin(SizeType n) const
    {
        return ConstLocalIterator(table_.begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The first element of the bucket, or end(n) if the bucket is empty.
     */
    ConstLocalIterator
    cbegin(SizeType n) const
    {
        return ConstLocalIterator(table_.begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The position after the last element of the bucket.
     */
    LocalIterator
    end(SizeType n)
    {
        return LocalIterator(table_.end(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The position after the last element of the bucket.
     */
    ConstLocalIterator
    end(SizeType n) const
    {
        return ConstLocalIterator(table_.end(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The position after the last element of the bucket.
     */
    ConstLocalIterator
    cend(SizeType n) const
    {
        return ConstLocalIterator(table_.end(n));
    }

    /**
     * @return The number of buckets, which is never 0.
     */
    SizeType
    bucketCount() const
    {
        return table_.bucketCount();
    }

    /**
     * @return The largest possible number of buckets.
     */
    SizeType
    maxBucketCount() const
    {
        return table_.maxBucketCount();
    }

    /**
     * @param n The index of a bucket.
     * @return The number of elements in the bucket.
     */
    SizeType
    bucketSize(SizeType n) const
    {
        return table_.bucketSize(n);
    }

    /**
     * @param k A key.
     * @return The index of the bucket for the key.
     */
    SizeType
    bucket(Key const& k) const
    {
        XRPL_ASSERT(
            bucketCount() != 0,
            "beast::detail::AgedUnorderedContainer::bucket : nonzero bucket "
            "count");
        return table_.bucket(k);
    }

    //--------------------------------------------------------------------------
    //
    // Hash policy
    //
    //--------------------------------------------------------------------------

    /**
     * @return The average number of elements for each bucket.
     */
    float
    loadFactor() const
    {
        return table_.loadFactor();
    }

    /**
     * @return The maximum load factor.
     */
    float
    maxLoadFactor() const
    {
        return table_.maxLoadFactor();
    }

    /**
     * Raise the maximum load factor. A value below the current one has no effect.
     *
     * @param ml The new maximum load factor.
     */
    void
    maxLoadFactor(float ml)
    {
        table_.setMaxLoadFactor(ml);
    }

    /**
     * Change the number of buckets.
     *
     * @param count The new number of buckets. The container uses a larger number if this one
     *              is 0 or puts the container above its maximum load factor.
     */
    void
    rehash(SizeType count)
    {
        table_.rehash(count);
    }

    /**
     * Make room for a number of elements.
     *
     * @param count The number of elements.
     */
    void
    reserve(SizeType count)
    {
        rehash(std::ceil(count / maxLoadFactor()));
    }

    //--------------------------------------------------------------------------
    //
    // Observers
    //
    //--------------------------------------------------------------------------

    /**
     * @return A copy of the hash function.
     */
    Hasher
    hashFunction() const
    {
        return table_.hashFunction();
    }

    /**
     * @return A copy of the key equality.
     */
    KeyEq
    keyEq() const
    {
        return table_.keyEq();
    }

    //--------------------------------------------------------------------------
    //
    // Comparison
    //
    //--------------------------------------------------------------------------

    // This differs from the standard in that the comparison
    // is only done on the key portion of the value type, ignoring
    // the mapped type.
    //
    template <
        bool OtherIsMap,
        class OtherKey,
        class OtherT,
        class OtherDuration,
        class OtherHash,
        class OtherAllocator,
        bool MaybeMulti = IsMulti>
    bool
    operator==(AgedUnorderedContainer<
               false,
               OtherIsMap,
               OtherKey,
               OtherT,
               OtherDuration,
               OtherHash,
               KeyEqual,
               OtherAllocator> const& other) const
        requires(!MaybeMulti);

    template <
        bool OtherIsMap,
        class OtherKey,
        class OtherT,
        class OtherDuration,
        class OtherHash,
        class OtherAllocator,
        bool MaybeMulti = IsMulti>
    bool
    operator==(AgedUnorderedContainer<
               true,
               OtherIsMap,
               OtherKey,
               OtherT,
               OtherDuration,
               OtherHash,
               KeyEqual,
               OtherAllocator> const& other) const
        requires MaybeMulti;

private:
    bool
    wouldExceed(SizeType additional) const
    {
        return size() + additional > bucketCount() * maxLoadFactor();
    }

    /**
     * Add buckets if the container cannot take more elements at or below its maximum load
     * factor.
     *
     * @param additional The number of elements that the caller adds.
     */
    void
    maybeRehash(SizeType additional)
    {
        if (wouldExceed(additional))
            table_.resize(size() + additional);
        XRPL_ASSERT(
            loadFactor() <= maxLoadFactor(),
            "beast::detail::AgedUnorderedContainer::maybeRehash : maximum "
            "load factor");
    }

    // map, set
    /**
     * Insert a copy of a value, unless an element has its key. The caller makes room in the
     * buckets first.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @param value The value to copy.
     * @return The position of the element with the key, and whether the insertion took place.
     */
    template <bool MaybeMulti = IsMulti>
    auto
    insertUnchecked(ValueType const& value) -> std::pair<Iterator, bool>
        requires(!MaybeMulti);

    // multimap, multiset
    /**
     * Insert a copy of a value. The caller makes room in the buckets first.
     *
     * @tparam MaybeMulti Whether the container permits equal keys.
     * @param value The value to copy.
     * @return The position of the new element.
     */
    template <bool MaybeMulti = IsMulti>
    auto
    insertUnchecked(ValueType const& value) -> Iterator
        requires MaybeMulti;

    template <class InputIt>
    void
    insertUnchecked(InputIt first, InputIt last)
    {
        for (; first != last; ++first)
            insertUnchecked(*first);
    }

    template <class InputIt>
    void
    insert(InputIt first, InputIt last, std::input_iterator_tag)
    {
        for (; first != last; ++first)
            insert(*first);
    }

    template <class InputIt>
    void
    insert(InputIt first, InputIt last, std::random_access_iterator_tag)
    {
        auto const n(std::distance(first, last));
        maybeRehash(n);
        insertUnchecked(first, last);
    }

    template <bool IsConst, class OtherIterator>
    void
    touch(
        beast::detail::AgedContainerIterator<IsConst, OtherIterator> pos,
        ClockType::time_point const& now)
    {
        auto& e(*pos.iterator());
        e.when = now;
        chronological.list_.erase(chronological.list_.iterator_to(e));
        chronological.list_.push_back(e);
    }

    /**
     * Exchange the allocator and the clock with another container.
     *
     * @tparam MaybePropagate Whether a swap exchanges the allocators.
     * @param other The container to exchange with.
     */
    template <
        bool MaybePropagate = std::allocator_traits<Allocator>::propagate_on_container_swap::value>
    void
    swapData(AgedUnorderedContainer& other) noexcept
        requires MaybePropagate
    {
        std::swap(config_.alloc(), other.config_.alloc());
        std::swap(config_.clock, other.config_.clock);
    }

    /**
     * Exchange the clock with another container.
     *
     * @tparam MaybePropagate Whether a swap exchanges the allocators.
     * @param other The container to exchange with.
     */
    template <
        bool MaybePropagate = std::allocator_traits<Allocator>::propagate_on_container_swap::value>
    void
    swapData(AgedUnorderedContainer& other) noexcept
        requires(!MaybePropagate)
    {
        std::swap(config_.clock, other.config_.clock);
    }

private:
    ConfigT config_;
    Table table_;
};

//------------------------------------------------------------------------------

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock)
    : config_(clock), table_(config_.alloc(), Hash(), KeyEqual())
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, Hash const& hash)
    : config_(clock), table_(config_.alloc(), hash, KeyEqual())
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq)
    : config_(clock), table_(config_.alloc(), Hash(), keyEq)
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, Allocator const& alloc)
    : config_(clock, alloc), table_(config_.alloc(), Hash(), KeyEqual())
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, KeyEqual const& keyEq)
    : config_(clock), table_(config_.alloc(), hash, keyEq)
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, Allocator const& alloc)
    : config_(clock, alloc), table_(config_.alloc(), hash, KeyEqual())
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq, Allocator const& alloc)
    : config_(clock, alloc), table_(config_.alloc(), Hash(), keyEq)
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc)
    : config_(clock, alloc), table_(config_.alloc(), hash, keyEq)
{
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock)
    : AgedUnorderedContainer(clock)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, Hash const& hash)
    : AgedUnorderedContainer(clock, hash)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, KeyEqual const& keyEq)
    : AgedUnorderedContainer(clock, keyEq)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, Allocator const& alloc)
    : AgedUnorderedContainer(clock, alloc)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq)
    : AgedUnorderedContainer(clock, hash, keyEq)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, hash, alloc)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        KeyEqual const& keyEq,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, keyEq, alloc)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class InputIt>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        InputIt first,
        InputIt last,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, hash, keyEq, alloc)
{
    insert(first, last);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(AgedUnorderedContainer const& other)
    : AgedUnorderedContainer(
          other.config_.clock.get(),
          other.table_.hashFunction(),
          other.table_.keyEq(),
          ElementAllocatorTraits::select_on_container_copy_construction(other.config_.alloc()))
{
    insert(other.cbegin(), other.cend());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(AgedUnorderedContainer const& other, Allocator const& alloc)
    : AgedUnorderedContainer(
          other.config_.clock.get(),
          other.table_.hashFunction(),
          other.table_.keyEq(),
          alloc)
{
    insert(other.cbegin(), other.cend());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(AgedUnorderedContainer&& other)
    : config_(std::move(other.config_)), table_(std::move(other.table_))
{
    chronological.list_ = std::move(other.chronological.list_);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
        AgedUnorderedContainer&& other,
        Allocator const& alloc)
    : AgedUnorderedContainer(
          other.config_.clock.get(),
          other.table_.hashFunction(),
          other.table_.keyEq(),
          alloc)
{
    insert(other.cbegin(), other.cend());
    other.clear();
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(std::initializer_list<ValueType> init, ClockType& clock)
    : AgedUnorderedContainer(clock)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash)
    : AgedUnorderedContainer(clock, hash)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        KeyEqual const& keyEq)
    : AgedUnorderedContainer(clock, keyEq)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, alloc)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq)
    : AgedUnorderedContainer(clock, hash, keyEq)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, hash, alloc)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        KeyEqual const& keyEq,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, keyEq, alloc)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc)
    : AgedUnorderedContainer(clock, hash, keyEq, alloc)
{
    insert(init.begin(), init.end());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::
    ~AgedUnorderedContainer()
{
    clear();
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator=(
    AgedUnorderedContainer const& other) -> AgedUnorderedContainer&
{
    if (this != &other)
    {
        SizeType const n(other.size());
        clear();
        // The table changes first, because only that change can throw.
        table_.reset(other.config_.alloc(), other.table_);
        config_ = other.config_;
        maybeRehash(n);
        insertUnchecked(other.begin(), other.end());
    }
    return *this;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator=(
    AgedUnorderedContainer&& other) -> AgedUnorderedContainer&
{
    SizeType const n(other.size());
    clear();
    // The table changes first, because only that change can throw.
    table_.reset(other.config_.alloc(), other.table_);
    config_ = std::move(other.config_);
    maybeRehash(n);
    insertUnchecked(other.begin(), other.end());
    other.clear();
    return *this;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator=(
    std::initializer_list<ValueType> init) -> AgedUnorderedContainer&
{
    clear();
    insert(init);
    return *this;
}

//------------------------------------------------------------------------------

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class K, bool MaybeMulti, bool MaybeMap>
std::conditional_t<IsMap, T, void*>&
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::at(K const& k)
    requires(MaybeMap && !MaybeMulti)
{
    auto const iter(table_.find(k));
    if (iter == table_.end())
        throw std::out_of_range("key not found");
    return iter->value.second;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class K, bool MaybeMulti, bool MaybeMap>
std::conditional<IsMap, T, void*>::type const&
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::at(
    K const& k) const
    requires(MaybeMap && !MaybeMulti)
{
    auto const iter(table_.find(k));
    if (iter == table_.end())
        throw std::out_of_range("key not found");
    return iter->value.second;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, bool MaybeMap>
std::conditional_t<IsMap, T, void*>&
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator[](
    Key const& key)
    requires(MaybeMap && !MaybeMulti)
{
    maybeRehash(1);
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(key, d));
    if (result.second)
    {
        Element* const p(newElement(
            std::piecewise_construct, std::forward_as_tuple(key), std::forward_as_tuple()));
        table_.insertCommit(*p, d);
        chronological.list_.push_back(*p);
        return p->value.second;
    }
    return result.first->value.second;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, bool MaybeMap>
std::conditional_t<IsMap, T, void*>&
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator[](
    Key&& key)
    requires(MaybeMap && !MaybeMulti)
{
    maybeRehash(1);
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(key, d));
    if (result.second)
    {
        Element* const p(newElement(
            std::piecewise_construct,
            std::forward_as_tuple(std::move(key)),
            std::forward_as_tuple()));
        table_.insertCommit(*p, d);
        chronological.list_.push_back(*p);
        return p->value.second;
    }
    return result.first->value.second;
}

//------------------------------------------------------------------------------

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
void
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::clear()
{
    for (auto iter(chronological.list_.begin()); iter != chronological.list_.end();)
        unlinkAndDeleteElement(&*iter++);
    chronological.list_.clear();
    table_.clear();
}

// map, set
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insert(
    ValueType const& value) -> std::pair<Iterator, bool>
    requires(!MaybeMulti)
{
    maybeRehash(1);
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(extract(value), d));
    if (result.second)
    {
        Element* const p(newElement(value));
        auto const iter(table_.insertCommit(*p, d));
        chronological.list_.push_back(*p);
        return std::make_pair(Iterator(iter), true);
    }
    return std::make_pair(Iterator(result.first), false);
}

// multimap, multiset
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insert(
    ValueType const& value) -> Iterator
    requires MaybeMulti
{
    maybeRehash(1);
    auto p(newOwnedElement(value));
    auto const iter(table_.insert(*p));
    chronological.list_.push_back(*p.release());
    return Iterator(iter);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, bool MaybeMap>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insert(
    ValueType&& value) -> std::pair<Iterator, bool>
    requires(!MaybeMulti && !MaybeMap)
{
    maybeRehash(1);
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(extract(value), d));
    if (result.second)
    {
        Element* const p(newElement(std::move(value)));
        auto const iter(table_.insertCommit(*p, d));
        chronological.list_.push_back(*p);
        return std::make_pair(Iterator(iter), true);
    }
    return std::make_pair(Iterator(result.first), false);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, bool MaybeMap>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insert(
    ValueType&& value) -> Iterator
    requires(MaybeMulti && !MaybeMap)
{
    maybeRehash(1);
    auto p(newOwnedElement(std::move(value)));
    auto const iter(table_.insert(*p));
    chronological.list_.push_back(*p.release());
    return Iterator(iter);
}

// set, map
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, class... Args>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::emplace(
    Args&&... args) -> std::pair<Iterator, bool>
    requires(!MaybeMulti)
{
    maybeRehash(1);
    // VFALCO NOTE Its unfortunate that we need to
    //             construct element here
    auto p(newOwnedElement(std::forward<Args>(args)...));
    auto const result(table_.insert(*p));
    if (result.second)
    {
        chronological.list_.push_back(*p.release());
        return std::make_pair(Iterator(result.first), true);
    }
    return std::make_pair(Iterator(result.first), false);
}

// multiset, multimap
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, class... Args>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::emplace(
    Args&&... args) -> Iterator
    requires MaybeMulti
{
    maybeRehash(1);
    auto p(newOwnedElement(std::forward<Args>(args)...));
    auto const iter(table_.insert(*p));
    chronological.list_.push_back(*p.release());
    return Iterator(iter);
}

// set, map
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti, class... Args>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::emplaceHint(
    ConstIterator /*hint*/,
    Args&&... args) -> std::pair<Iterator, bool>
    requires(!MaybeMulti)
{
    maybeRehash(1);
    // VFALCO NOTE Its unfortunate that we need to
    //             construct element here
    auto p(newOwnedElement(std::forward<Args>(args)...));
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(extract(p->value), d));
    if (result.second)
    {
        auto const iter(table_.insertCommit(*p, d));
        chronological.list_.push_back(*p.release());
        return std::make_pair(Iterator(iter), true);
    }
    return std::make_pair(Iterator(result.first), false);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool IsConst, class OtherIterator>
beast::detail::AgedContainerIterator<false, OtherIterator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::erase(
    beast::detail::AgedContainerIterator<IsConst, OtherIterator> pos)
{
    unlinkAndDeleteElement(&*(pos++).iterator());
    return beast::detail::AgedContainerIterator<false, OtherIterator>(pos.iterator());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool IsConst, class OtherIterator>
beast::detail::AgedContainerIterator<false, OtherIterator>
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::erase(
    beast::detail::AgedContainerIterator<IsConst, OtherIterator> first,
    beast::detail::AgedContainerIterator<IsConst, OtherIterator> last)
{
    for (; first != last;)
        unlinkAndDeleteElement(&*(first++).iterator());

    return beast::detail::AgedContainerIterator<false, OtherIterator>(first.iterator());
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class K>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::erase(K const& k)
    -> SizeType
{
    auto const range(table_.equalRange(k));
    SizeType n(0);
    for (auto iter(range.first); iter != range.second; ++n)
        unlinkAndDeleteElement(&*iter++);
    return n;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
void
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::swap(
    AgedUnorderedContainer& other) noexcept
{
    swapData(other);
    chronological.list_.swap(other.chronological.list_);
    table_.swap(other.table_);
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <class K>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::touch(K const& k)
    -> SizeType
{
    auto const now(clock().now());
    SizeType n(0);
    auto const range(equal_range(k));
    for (auto iter : range)
    {
        touch(iter, now);
        ++n;
    }
    return n;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <
    bool OtherIsMap,
    class OtherKey,
    class OtherT,
    class OtherDuration,
    class OtherHash,
    class OtherAllocator,
    bool MaybeMulti>
bool
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator==(
    AgedUnorderedContainer<
        false,
        OtherIsMap,
        OtherKey,
        OtherT,
        OtherDuration,
        OtherHash,
        KeyEqual,
        OtherAllocator> const& other) const
    requires(!MaybeMulti)
{
    if (size() != other.size())
        return false;
    for (auto iter(cbegin()), last(cend()), otherLast(other.cend()); iter != last; ++iter)
    {
        auto const otherIter(other.find(extract(*iter)));
        if (otherIter == otherLast)
            return false;
    }
    return true;
}

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <
    bool OtherIsMap,
    class OtherKey,
    class OtherT,
    class OtherDuration,
    class OtherHash,
    class OtherAllocator,
    bool MaybeMulti>
bool
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::operator==(
    AgedUnorderedContainer<
        true,
        OtherIsMap,
        OtherKey,
        OtherT,
        OtherDuration,
        OtherHash,
        KeyEqual,
        OtherAllocator> const& other) const
    requires MaybeMulti
{
    if (size() != other.size())
        return false;
    for (auto iter(cbegin()), last(cend()); iter != last;)
    {
        auto const& k(extract(*iter));
        auto const eq(equalRange(k));
        auto const oeq(other.equalRange(k));
#if BEAST_NO_CXX14_IS_PERMUTATION
        if (std::distance(eq.first, eq.second) != std::distance(oeq.first, oeq.second) ||
            !std::is_permutation(eq.first, eq.second, oeq.first))
            return false;
#else
        if (!std::is_permutation(eq.first, eq.second, oeq.first, oeq.second))
            return false;
#endif
        iter = eq.second;
    }
    return true;
}

//------------------------------------------------------------------------------

// map, set
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insertUnchecked(
    ValueType const& value) -> std::pair<Iterator, bool>
    requires(!MaybeMulti)
{
    typename ContType::insert_commit_data d;
    auto const result(table_.insertCheck(extract(value), d));
    if (result.second)
    {
        Element* const p(newElement(value));
        auto const iter(table_.insertCommit(*p, d));
        chronological.list_.push_back(*p);
        return std::make_pair(Iterator(iter), true);
    }
    return std::make_pair(Iterator(result.first), false);
}

// multimap, multiset
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
template <bool MaybeMulti>
auto
AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>::insertUnchecked(
    ValueType const& value) -> Iterator
    requires MaybeMulti
{
    auto p(newOwnedElement(value));
    auto const iter(table_.insert(*p));
    chronological.list_.push_back(*p.release());
    return Iterator(iter);
}

//------------------------------------------------------------------------------

}  // namespace detail

//------------------------------------------------------------------------------

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
struct IsAgedContainer<
    beast::detail::AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>>
    : std::true_type
{
    explicit IsAgedContainer() = default;
};

// Free functions

template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
void
swap(
    beast::detail::AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>&
        lhs,
    beast::detail::AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>&
        rhs) noexcept
{
    lhs.swap(rhs);
}

/**
 * Expire aged container items past the specified age.
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator,
    class Rep,
    class Period>
std::size_t
expire(
    beast::detail::AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>&
        c,
    std::chrono::duration<Rep, Period> const& age) noexcept
{
    std::size_t n(0);
    auto const expired(c.clock().now() - age);
    for (auto iter(c.chronological.cbegin());
         iter != c.chronological.cend() && iter.when() <= expired;)
    {
        iter = c.erase(iter);
        ++n;
    }
    return n;
}

}  // namespace beast
