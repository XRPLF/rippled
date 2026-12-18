#pragma once

#include <xrpl/beast/container/aged_container.h>
#include <xrpl/beast/container/detail/aged_associative_container.h>
#include <xrpl/beast/container/detail/aged_container_base.h>
#include <xrpl/beast/container/detail/aged_container_iterator.h>

#include <boost/multi_index/ordered_index.hpp>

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
 * The base class of an ordered aged container.
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Compare The key comparison type.
 * @tparam Allocator The allocator type.
 */
template <bool IsMulti, bool IsMap, class Key, class T, class Clock, class Compare, class Allocator>
using AgedOrderedContainerBase = AgedContainerBase<
    IsMulti,
    IsMap,
    Key,
    T,
    Clock,
    Allocator,
    std::conditional_t<
        IsMulti,
        boost::multi_index::ordered_non_unique<AgedContainerKeyOf<IsMap, Key, T, Clock>, Compare>,
        boost::multi_index::ordered_unique<AgedContainerKeyOf<IsMap, Key, T, Clock>, Compare>>>;

/**
 * Associative container where each element is also indexed by time.
 *
 * This container mirrors the interface of the standard library ordered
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
 * @tparam Compare The key comparison type.
 * @tparam Allocator The allocator type.
 *
 * @see AgedSet, AgedMultiset, AgedMap, AgedMultimap
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock = std::chrono::steady_clock,
    class Compare = std::less<Key>,
    class Allocator = std::allocator<std::conditional_t<IsMap, std::pair<Key const, T>, Key>>>
class AgedOrderedContainer
    : public AgedOrderedContainerBase<IsMulti, IsMap, Key, T, Clock, Compare, Allocator>
{
    using Base = AgedOrderedContainerBase<IsMulti, IsMap, Key, T, Clock, Compare, Allocator>;
    using KeyIndexType = Base::KeyIndexType;

    /**
     * Compares the keys of two values of a map.
     */
    class PairValueCompare : public Compare
    {
    public:
        using FirstArgument = Base::ValueType;
        using SecondArgument = Base::ValueType;
        using ResultType = bool;

        /**
         * @param lhs The first value.
         * @param rhs The second value.
         * @return true if the key of lhs orders before the key of rhs.
         */
        bool
        operator()(Base::ValueType const& lhs, Base::ValueType const& rhs) const
        {
            return Compare::operator()(lhs.first, rhs.first);
        }

    private:
        friend AgedOrderedContainer;

        /**
         * @param compare The key comparison.
         */
        PairValueCompare(Compare const& compare) : Compare(compare)
        {
        }
    };

public:
    using ClockType = Base::ClockType;
    using ValueType = Base::ValueType;
    using SizeType = Base::SizeType;
    using Iterator = Base::Iterator;
    using ConstIterator = Base::ConstIterator;

    // Introspection (for unit tests)
    using IsUnorderedType = std::false_type;

    using KeyCompare = Compare;
    using ValueCompare = std::conditional_t<IsMap, PairValueCompare, Compare>;

    using ReverseIterator = AgedContainerIterator<!IsMap, typename KeyIndexType::reverse_iterator>;
    using ConstReverseIterator =
        AgedContainerIterator<true, typename KeyIndexType::reverse_iterator>;

    //--------------------------------------------------------------------------
    //
    // Construction
    //
    //--------------------------------------------------------------------------

    AgedOrderedContainer() = delete;

    /**
     * @param clock The clock that gives the time of an element.
     */
    explicit AgedOrderedContainer(ClockType& clock)
        : AgedOrderedContainer(clock, Compare(), Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param comp The key comparison.
     */
    AgedOrderedContainer(ClockType& clock, Compare const& comp)
        : AgedOrderedContainer(clock, comp, Allocator())
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param alloc The allocator.
     */
    AgedOrderedContainer(ClockType& clock, Allocator const& alloc)
        : AgedOrderedContainer(clock, Compare(), alloc)
    {
    }

    /**
     * @param clock The clock that gives the time of an element.
     * @param comp The key comparison.
     * @param alloc The allocator.
     */
    AgedOrderedContainer(ClockType& clock, Compare const& comp, Allocator const& alloc)
        : Base(clock, ctorArgs(comp), alloc)
    {
    }

    /**
     * Construct a container with a copy of each value of a range.
     *
     * @tparam InputIt The iterator type of the range.
     * @tparam Args The types of the key comparison and the allocator, each of which is optional.
     * @param first The start of the range.
     * @param last The end of the range.
     * @param clock The clock that gives the time of an element.
     * @param args The key comparison and the allocator.
     */
    template <class InputIt, class... Args>
    AgedOrderedContainer(InputIt first, InputIt last, ClockType& clock, Args const&... args)
        requires(std::is_constructible_v<AgedOrderedContainer, ClockType&, Args const&...>)
        : AgedOrderedContainer(clock, args...)
    {
        this->insert(first, last);
    }

    /**
     * Construct a container with a copy of each value of a list.
     *
     * @tparam Args The types of the key comparison and the allocator, each of which is optional.
     * @param init The list.
     * @param clock The clock that gives the time of an element.
     * @param args The key comparison and the allocator.
     */
    template <class... Args>
    AgedOrderedContainer(
        std::initializer_list<ValueType> init,
        ClockType& clock,
        Args const&... args)
        requires(std::is_constructible_v<AgedOrderedContainer, ClockType&, Args const&...>)
        : AgedOrderedContainer(clock, args...)
    {
        this->insert(init.begin(), init.end());
    }

    /**
     * Copy the elements of another container. Each copy gets the time of the clock.
     *
     * @param other The container to copy from.
     */
    AgedOrderedContainer(AgedOrderedContainer const& other)
        : AgedOrderedContainer(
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
    AgedOrderedContainer(AgedOrderedContainer const& other, Allocator const& alloc)
        : AgedOrderedContainer(other.clock_, other.keyComp(), alloc)
    {
        this->insert(other.cbegin(), other.cend());
    }

    /**
     * Take the elements of another container, with their times and the order of their age.
     *
     * @param other The container to move from, which becomes empty.
     */
    AgedOrderedContainer(AgedOrderedContainer&& other) = default;

    /**
     * Copy the elements of another container, which becomes empty. Each copy gets the time of
     * the clock.
     *
     * @param other The container to move from.
     * @param alloc The allocator.
     */
    AgedOrderedContainer(
        // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
        AgedOrderedContainer&& other,
        Allocator const& alloc)
        : AgedOrderedContainer(std::as_const(other), alloc)
    {
        other.clear();
    }

    ~AgedOrderedContainer() = default;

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
    AgedOrderedContainer&
    operator=(AgedOrderedContainer const& other)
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
    AgedOrderedContainer&
    // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
    operator=(AgedOrderedContainer&& other)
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
    AgedOrderedContainer&
    operator=(std::initializer_list<ValueType> init)
    {
        this->clear();
        this->insert(init);
        return *this;
    }

    /**
     * Exchange the elements, the clock and the key comparison with another container.
     *
     * As for a standard container, the allocators must be equal or must propagate on a swap.
     *
     * @param other The other container.
     */
    void
    swap(AgedOrderedContainer& other) noexcept(std::is_nothrow_swappable_v<Compare>)
    {
        Base::swap(other);
    }

    //--------------------------------------------------------------------------
    //
    // Iterators
    //
    //--------------------------------------------------------------------------

    /**
     * @return The reverse iterator to the element with the largest key.
     */
    ReverseIterator
    rbegin()
    {
        return ReverseIterator(this->keyIndex().rbegin());
    }

    /**
     * @return The reverse iterator to the element with the largest key.
     */
    ConstReverseIterator
    rbegin() const
    {
        return ConstReverseIterator(this->keyIndex().rbegin());
    }

    /**
     * @return The reverse iterator to the element with the largest key.
     */
    ConstReverseIterator
    crbegin() const
    {
        return ConstReverseIterator(this->keyIndex().rbegin());
    }

    /**
     * @return The reverse iterator after the element with the smallest key.
     */
    ReverseIterator
    rend()
    {
        return ReverseIterator(this->keyIndex().rend());
    }

    /**
     * @return The reverse iterator after the element with the smallest key.
     */
    ConstReverseIterator
    rend() const
    {
        return ConstReverseIterator(this->keyIndex().rend());
    }

    /**
     * @return The reverse iterator after the element with the smallest key.
     */
    ConstReverseIterator
    crend() const
    {
        return ConstReverseIterator(this->keyIndex().rend());
    }

    //--------------------------------------------------------------------------
    //
    // Lookup
    //
    //--------------------------------------------------------------------------

    /**
     * @tparam K The key type, or a type that converts to it or that the key comparison accepts.
     * @param k The key.
     * @return The iterator to the first element with a key that is not before k.
     */
    template <class K>
    Iterator
    lowerBound(K const& k)
    {
        return Iterator(this->keyIndex().lower_bound(Base::lookupKey(k)));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key comparison accepts.
     * @param k The key.
     * @return The iterator to the first element with a key that is not before k.
     */
    template <class K>
    ConstIterator
    lowerBound(K const& k) const
    {
        return ConstIterator(this->keyIndex().lower_bound(Base::lookupKey(k)));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key comparison accepts.
     * @param k The key.
     * @return The iterator to the first element with a key that is after k.
     */
    template <class K>
    Iterator
    upperBound(K const& k)
    {
        return Iterator(this->keyIndex().upper_bound(Base::lookupKey(k)));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key comparison accepts.
     * @param k The key.
     * @return The iterator to the first element with a key that is after k.
     */
    template <class K>
    ConstIterator
    upperBound(K const& k) const
    {
        return ConstIterator(this->keyIndex().upper_bound(Base::lookupKey(k)));
    }

    //--------------------------------------------------------------------------
    //
    // Observers
    //
    //--------------------------------------------------------------------------

    /**
     * @return A copy of the key comparison.
     */
    KeyCompare
    keyComp() const
    {
        return this->keyIndex().key_comp();
    }

    /**
     * @return A comparison of the keys of two values.
     */
    ValueCompare
    valueComp() const
    {
        return ValueCompare(keyComp());
    }

    //--------------------------------------------------------------------------
    //
    // Comparison
    //
    //--------------------------------------------------------------------------

    /**
     * Compare the keys of two containers. This differs from the standard in that the comparison
     * ignores the mapped values.
     *
     * @tparam OtherIsMulti true if the other container can have equal keys.
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if the containers have equal keys in the same order.
     */
    template <
        bool OtherIsMulti,
        bool OtherIsMap,
        class OtherT,
        class OtherDuration,
        class OtherAllocator>
    bool
    operator==(AgedOrderedContainer<
               OtherIsMulti,
               OtherIsMap,
               Key,
               OtherT,
               OtherDuration,
               Compare,
               OtherAllocator> const& other) const
    {
        return this->size() == other.size() &&
            std::equal(
                   this->cbegin(),
                   this->cend(),
                   other.cbegin(),
                   other.cend(),
                   [](ValueType const& lhs, auto const& rhs) {
                       return Base::keyOf(lhs) ==
                           AgedAssociativeContainerExtractT<OtherIsMap>()(rhs);
                   });
    }

    /**
     * Compare two containers in the order of their values.
     *
     * @tparam OtherIsMulti true if the other container can have equal keys.
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if this container orders before the other container.
     */
    template <
        bool OtherIsMulti,
        bool OtherIsMap,
        class OtherT,
        class OtherDuration,
        class OtherAllocator>
    bool
    operator<(AgedOrderedContainer<
              OtherIsMulti,
              OtherIsMap,
              Key,
              OtherT,
              OtherDuration,
              Compare,
              OtherAllocator> const& other) const
    {
        return std::lexicographical_compare(
            this->cbegin(), this->cend(), other.cbegin(), other.cend(), valueComp());
    }

    /**
     * Compare two containers in the order of their values.
     *
     * @tparam OtherIsMulti true if the other container can have equal keys.
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if this container does not order after the other container.
     */
    template <
        bool OtherIsMulti,
        bool OtherIsMap,
        class OtherT,
        class OtherDuration,
        class OtherAllocator>
    bool
    operator<=(AgedOrderedContainer<
               OtherIsMulti,
               OtherIsMap,
               Key,
               OtherT,
               OtherDuration,
               Compare,
               OtherAllocator> const& other) const
    {
        return !(other < *this);
    }

    /**
     * Compare two containers in the order of their values.
     *
     * @tparam OtherIsMulti true if the other container can have equal keys.
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if this container orders after the other container.
     */
    template <
        bool OtherIsMulti,
        bool OtherIsMap,
        class OtherT,
        class OtherDuration,
        class OtherAllocator>
    bool
    operator>(AgedOrderedContainer<
              OtherIsMulti,
              OtherIsMap,
              Key,
              OtherT,
              OtherDuration,
              Compare,
              OtherAllocator> const& other) const
    {
        return other < *this;
    }

    /**
     * Compare two containers in the order of their values.
     *
     * @tparam OtherIsMulti true if the other container can have equal keys.
     * @tparam OtherIsMap true if the value of the other container is a pair.
     * @tparam OtherT The mapped type of the other container.
     * @tparam OtherDuration The clock type of the other container.
     * @tparam OtherAllocator The allocator type of the other container.
     * @param other The other container.
     * @return true if this container does not order before the other container.
     */
    template <
        bool OtherIsMulti,
        bool OtherIsMap,
        class OtherT,
        class OtherDuration,
        class OtherAllocator>
    bool
    operator>=(AgedOrderedContainer<
               OtherIsMulti,
               OtherIsMap,
               Key,
               OtherT,
               OtherDuration,
               Compare,
               OtherAllocator> const& other) const
    {
        return !(*this < other);
    }

private:
    /**
     * Replace the elements with copies of the elements of another container.
     *
     * @param other The container to copy from.
     * @param propagate Yes if this container takes the allocator of the other container.
     */
    void
    assignCopies(AgedOrderedContainer const& other, PropagateAllocator propagate)
    {
        // The container is empty and usable if the copy throws.
        this->clear();
        AgedOrderedContainer copy(
            other,
            propagate == PropagateAllocator::Yes ? other.getAllocator() : this->getAllocator());
        Base::assign(copy, propagate);
    }

    /**
     * @param comp The key comparison.
     * @return The constructor arguments of the indices.
     */
    static Base::ContType::ctor_args_list
    ctorArgs(Compare const& comp)
    {
        return Base::ctorArgs(
            typename KeyIndexType::ctor_args(AgedContainerKeyOf<IsMap, Key, T, Clock>(), comp));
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
 * @tparam Compare The key comparison type.
 * @tparam Allocator The allocator type.
 * @param lhs The first container.
 * @param rhs The second container.
 */
template <bool IsMulti, bool IsMap, class Key, class T, class Clock, class Compare, class Allocator>
void
swap(
    AgedOrderedContainer<IsMulti, IsMap, Key, T, Clock, Compare, Allocator>& lhs,
    AgedOrderedContainer<IsMulti, IsMap, Key, T, Clock, Compare, Allocator>&
        rhs) noexcept(noexcept(lhs.swap(rhs)))
{
    lhs.swap(rhs);
}

}  // namespace detail

using detail::swap;

//------------------------------------------------------------------------------

template <bool IsMulti, bool IsMap, class Key, class T, class Clock, class Compare, class Allocator>
struct IsAgedContainer<
    beast::detail::AgedOrderedContainer<IsMulti, IsMap, Key, T, Clock, Compare, Allocator>>
    : std::true_type
{
    explicit IsAgedContainer() = default;
};

}  // namespace beast
