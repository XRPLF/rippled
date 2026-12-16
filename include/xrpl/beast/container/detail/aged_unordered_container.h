#pragma once

#include <xrpl/beast/container/aged_container.h>
#include <xrpl/beast/container/detail/aged_associative_container.h>
#include <xrpl/beast/container/detail/aged_container_base.h>
#include <xrpl/beast/container/detail/aged_container_iterator.h>

#include <boost/multi_index/hashed_index.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <initializer_list>
#include <memory>
#include <type_traits>
#include <utility>

namespace beast {
namespace detail {

/**
 * The base class of an unordered aged container.
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Hash The hash function type.
 * @tparam KeyEqual The key equality type.
 * @tparam Allocator The allocator type.
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Hash,
    class KeyEqual,
    class Allocator>
using AgedUnorderedContainerBase = AgedContainerBase<
    IsMulti,
    IsMap,
    Key,
    T,
    Clock,
    Allocator,
    std::conditional_t<
        IsMulti,
        boost::multi_index::
            hashed_non_unique<AgedContainerKeyOf<IsMap, Key, T, Clock>, Hash, KeyEqual>,
        boost::multi_index::
            hashed_unique<AgedContainerKeyOf<IsMap, Key, T, Clock>, Hash, KeyEqual>>>;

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
 * A copy gets the time of the clock for each element. A move construction keeps the times.
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Hash The hash function type.
 * @tparam KeyEqual The key equality type.
 * @tparam Allocator The allocator type.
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
    : public AgedUnorderedContainerBase<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>
{
    using Base =
        AgedUnorderedContainerBase<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>;
    using KeyIndexType = Base::KeyIndexType;

public:
    using ClockType = Base::ClockType;
    using ValueType = Base::ValueType;
    using SizeType = Base::SizeType;
    using Iterator = Base::Iterator;
    using ConstIterator = Base::ConstIterator;

    // Introspection (for unit tests)
    using IsUnorderedType = std::true_type;

    using Hasher = Hash;
    // Named KeyEq, not KeyEqual: the latter is this template's own parameter,
    // and redeclaring a template parameter in its scope is ill-formed.
    using KeyEq = KeyEqual;

    using LocalIterator = AgedContainerIterator<!IsMap, typename KeyIndexType::local_iterator>;
    using ConstLocalIterator = AgedContainerIterator<true, typename KeyIndexType::local_iterator>;

    //--------------------------------------------------------------------------
    //
    // Construction
    //
    //--------------------------------------------------------------------------

    AgedUnorderedContainer() = delete;

    /**
     * @param clock The clock that gives the time of an element.
     */
    explicit AgedUnorderedContainer(ClockType& clock)
        : AgedUnorderedContainer(clock, Hash(), KeyEqual(), Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param hash The hash function.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash)
        : AgedUnorderedContainer(clock, hash, KeyEqual(), Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param keyEq The key equality.
     */
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq)
        : AgedUnorderedContainer(clock, Hash(), keyEq, Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(ClockType& clock, Allocator const& alloc)
        : AgedUnorderedContainer(clock, Hash(), KeyEqual(), alloc)
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param hash The hash function.
     * @param keyEq The key equality.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, KeyEqual const& keyEq)
        : AgedUnorderedContainer(clock, hash, keyEq, Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param hash The hash function.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(ClockType& clock, Hash const& hash, Allocator const& alloc)
        : AgedUnorderedContainer(clock, hash, KeyEqual(), alloc)
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param keyEq The key equality.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(ClockType& clock, KeyEqual const& keyEq, Allocator const& alloc)
        : AgedUnorderedContainer(clock, Hash(), keyEq, alloc)
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param hash The hash function.
     * @param keyEq The key equality.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(
        ClockType& clock,
        Hash const& hash,
        KeyEqual const& keyEq,
        Allocator const& alloc)
        : Base(clock, ctorArgs(hash, keyEq), alloc)
    {
    }

    /**
     * Construct a container with a copy of each value of a range.
     *
     * @tparam InputIt The iterator type of the range.
     * @tparam Args The types of the hash function, the key equality and the allocator, each of
     *              which is optional.
     * @param first The start of the range.
     * @param last The end of the range.
     * @param clock The clock that gives the time of an element.
     * @param args The hash function, the key equality and the allocator.
     */
    template <class InputIt, class... Args>
    AgedUnorderedContainer(InputIt first, InputIt last, ClockType& clock, Args const&... args)
        requires(std::is_constructible_v<AgedUnorderedContainer, ClockType&, Args const&...>)
        : AgedUnorderedContainer(clock, args...)
    {
        this->insert(first, last);
    }

    /**
     * Construct a container with a copy of each value of a list.
     *
     * @tparam Args The types of the hash function, the key equality and the allocator, each of
     *              which is optional.
     * @param init The list.
     * @param clock The clock that gives the time of an element.
     * @param args The hash function, the key equality and the allocator.
     */
    template <class... Args>
    AgedUnorderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Args const&... args)
        requires(std::is_constructible_v<AgedUnorderedContainer, ClockType&, Args const&...>)
        : AgedUnorderedContainer(clock, args...)
    {
        this->insert(init.begin(), init.end());
    }

    /**
     * Copy the elements of another container. Each copy gets the time of the clock.
     *
     * @param other The container to copy from.
     */
    AgedUnorderedContainer(AgedUnorderedContainer const& other)
        : AgedUnorderedContainer(
              other,
              std::allocator_traits<Allocator>::select_on_container_copy_construction(
                  other.getAllocator()))
    {
    }

    /**
     * Copy the elements of another container. Each copy gets the time of the clock.
     *
     * @param other The container to copy from.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(AgedUnorderedContainer const& other, Allocator const& alloc)
        : AgedUnorderedContainer(other.clock_, other.hashFunction(), other.keyEq(), alloc)
    {
        this->insert(other.cbegin(), other.cend());
    }

    /**
     * Take the elements of another container, with their times and the order of their age.
     *
     * @param other The container to move from, which becomes empty.
     */
    AgedUnorderedContainer(AgedUnorderedContainer&& other) = default;

    /**
     * Copy the elements of another container, which becomes empty. Each copy gets the time of
     * the clock.
     *
     * @param other The container to move from.
     * @param alloc The allocator.
     */
    AgedUnorderedContainer(
        // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
        AgedUnorderedContainer&& other,
        Allocator const& alloc)
        : AgedUnorderedContainer(std::as_const(other), alloc)
    {
        other.clear();
    }

    ~AgedUnorderedContainer() = default;

    /**
     * Replace the elements with copies of the elements of another container. Each copy gets the
     * time of the clock.
     *
     * As for a standard container, this container takes the allocator of the other container
     * only if the allocator type propagates on a copy assignment.
     *
     * @param other The container to copy from.
     * @return This container.
     */
    AgedUnorderedContainer&
    operator=(AgedUnorderedContainer const& other)
    {
        if (this != &other)
        {
            auto const propagate =
                std::allocator_traits<Allocator>::propagate_on_container_copy_assignment::value;
            assignCopies(other, PropagateAllocator{propagate});
        }
        return *this;
    }

    /**
     * Replace the elements with copies of the elements of another container, which becomes
     * empty. Each copy gets the time of the clock.
     *
     * As for a standard container, this container takes the allocator of the other container
     * only if the allocator type propagates on a move assignment.
     *
     * @param other The container to move from. An assignment of a container to itself has no
     *              effect.
     * @return This container.
     */
    AgedUnorderedContainer&
    // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
    operator=(AgedUnorderedContainer&& other)
    {
        if (this != &other)
        {
            auto const propagate =
                std::allocator_traits<Allocator>::propagate_on_container_move_assignment::value;
            assignCopies(other, PropagateAllocator{propagate});
            other.clear();
        }
        return *this;
    }

    /**
     * Replace the elements with copies of the values of a list.
     *
     * @param init The list.
     * @return This container.
     */
    AgedUnorderedContainer&
    operator=(std::initializer_list<ValueType> init)
    {
        this->clear();
        this->insert(init);
        return *this;
    }

    /**
     * Exchange the elements, the buckets, the clock, the hash function and the key equality
     * with another container.
     *
     * As for a standard container, the allocators must be equal or must propagate on a swap.
     *
     * @param other The other container.
     */
    void
    swap(AgedUnorderedContainer& other) noexcept(
        std::is_nothrow_swappable_v<Hash> && std::is_nothrow_swappable_v<KeyEqual>)
    {
        Base::swap(other);
    }

    //--------------------------------------------------------------------------
    //
    // Bucket interface
    //
    //--------------------------------------------------------------------------

    using Base::begin;
    using Base::cbegin;
    using Base::cend;
    using Base::end;

    /**
     * @param n The index of a bucket.
     * @return The iterator to the first element of the bucket.
     */
    LocalIterator
    begin(SizeType n)
    {
        return LocalIterator(this->keyIndex().begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The iterator to the first element of the bucket.
     */
    ConstLocalIterator
    begin(SizeType n) const
    {
        return ConstLocalIterator(this->keyIndex().begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The iterator to the first element of the bucket.
     */
    ConstLocalIterator
    cbegin(SizeType n) const
    {
        return ConstLocalIterator(this->keyIndex().begin(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The iterator after the last element of the bucket.
     */
    LocalIterator
    end(SizeType n)
    {
        return LocalIterator(this->keyIndex().end(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The iterator after the last element of the bucket.
     */
    ConstLocalIterator
    end(SizeType n) const
    {
        return ConstLocalIterator(this->keyIndex().end(n));
    }

    /**
     * @param n The index of a bucket.
     * @return The iterator after the last element of the bucket.
     */
    ConstLocalIterator
    cend(SizeType n) const
    {
        return ConstLocalIterator(this->keyIndex().end(n));
    }

    /**
     * @return The number of buckets.
     */
    SizeType
    bucketCount() const
    {
        return this->keyIndex().bucket_count();
    }

    /**
     * @return The largest number of buckets that the container can have.
     */
    SizeType
    maxBucketCount() const
    {
        return this->keyIndex().max_bucket_count();
    }

    /**
     * @param n The index of a bucket.
     * @return The number of elements in the bucket.
     */
    SizeType
    bucketSize(SizeType n) const
    {
        return this->keyIndex().bucket_size(n);
    }

    /**
     * @param k A key.
     * @return The index of the bucket for the key.
     */
    SizeType
    bucket(Key const& k) const
    {
        return this->keyIndex().bucket(k);
    }

    //--------------------------------------------------------------------------
    //
    // Hash policy
    //
    //--------------------------------------------------------------------------

    /**
     * @return The number of elements for each bucket.
     */
    [[nodiscard]] float
    loadFactor() const
    {
        return this->keyIndex().load_factor();
    }

    /**
     * @return The load factor above which the container adds buckets.
     */
    [[nodiscard]] float
    maxLoadFactor() const
    {
        return this->keyIndex().max_load_factor();
    }

    /**
     * Increase the load factor above which the container adds buckets.
     *
     * @param ml The new maximum load factor. A value that is not above the current one has no
     *           effect.
     */
    void
    maxLoadFactor(float ml)
    {
        // A value that is not a number is not above the current one.
        if (ml > maxLoadFactor())
            this->keyIndex().max_load_factor(ml);
    }

    /**
     * Add buckets.
     *
     * @param count The minimum number of buckets.
     */
    void
    rehash(SizeType count)
    {
        this->keyIndex().rehash(count);
    }

    /**
     * Add buckets for a number of elements.
     *
     * @param count The number of elements.
     */
    void
    reserve(SizeType count)
    {
        this->keyIndex().reserve(count);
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
        return this->keyIndex().hash_function();
    }

    /**
     * @return A copy of the key equality.
     */
    KeyEq
    keyEq() const
    {
        return this->keyIndex().key_eq();
    }

    //--------------------------------------------------------------------------
    //
    // Comparison
    //
    //--------------------------------------------------------------------------

    /**
     * Compare the keys of two containers with unique keys. This differs from the standard in
     * that the comparison ignores the mapped values.
     *
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherKey The key type of the other container.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherHash The hash function type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if the containers have the same keys.
     */
    template <
        bool OtherIsMap,
        class OtherKey,
        class OtherT,
        class OtherDuration,
        class OtherHash,
        class OtherAllocator>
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
        requires(!IsMulti)
    {
        if (this->size() != other.size())
            return false;
        for (auto iter(this->cbegin()), last(this->cend()), otherLast(other.cend()); iter != last;
             ++iter)
        {
            if (other.find(Base::keyOf(*iter)) == otherLast)
                return false;
        }
        return true;
    }

    /**
     * Compare the elements of two containers that can have equal keys.
     *
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherKey The key type of the other container.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherHash The hash function type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if, for each key, the values of one container are a permutation of the values
     *         of the other container.
     */
    template <
        bool OtherIsMap,
        class OtherKey,
        class OtherT,
        class OtherDuration,
        class OtherHash,
        class OtherAllocator>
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
        requires IsMulti
    {
        if (this->size() != other.size())
            return false;
        for (auto iter(this->cbegin()), last(this->cend()); iter != last;)
        {
            auto const& k(Base::keyOf(*iter));
            auto const eq(this->equalRange(k));
            auto const oeq(other.equalRange(k));
            if (!std::is_permutation(eq.first, eq.second, oeq.first, oeq.second))
                return false;
            iter = eq.second;
        }
        return true;
    }

private:
    /**
     * Replace the elements with copies of the elements of another container.
     *
     * @param other The container to copy from.
     * @param propagate Yes if this container takes the allocator of the other container.
     */
    void
    assignCopies(AgedUnorderedContainer const& other, PropagateAllocator propagate)
    {
        // The container is empty and usable if the copy throws.
        this->clear();
        AgedUnorderedContainer copy(
            other,
            propagate == PropagateAllocator::Yes ? other.getAllocator() : this->getAllocator());
        Base::assign(copy, propagate);
    }

    /**
     * @param hash The hash function.
     * @param keyEq The key equality.
     * @return The constructor arguments of the indices.
     */
    static Base::ContType::ctor_args_list
    ctorArgs(Hash const& hash, KeyEqual const& keyEq)
    {
        // A bucket count of 0 gives the smallest number of buckets.
        return Base::ctorArgs(
            typename KeyIndexType::ctor_args(
                0, AgedContainerKeyOf<IsMap, Key, T, Clock>(), hash, keyEq));
    }
};

/**
 * Exchange the contents of two containers.
 *
 * The function is in the namespace of the container, so that a call without a namespace finds it.
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Hash The hash function type.
 * @tparam KeyEqual The key equality type.
 * @tparam Allocator The allocator type.
 * @param lhs The first container.
 * @param rhs The second container.
 */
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
    AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>& lhs,
    AgedUnorderedContainer<IsMulti, IsMap, Key, T, Clock, Hash, KeyEqual, Allocator>&
        rhs) noexcept(noexcept(lhs.swap(rhs)))
{
    lhs.swap(rhs);
}

}  // namespace detail

using detail::swap;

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

}  // namespace beast
