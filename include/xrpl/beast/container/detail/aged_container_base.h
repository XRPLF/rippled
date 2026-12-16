#pragma once

#include <xrpl/beast/clock/abstract_clock.h>
#include <xrpl/beast/container/detail/aged_associative_container.h>
#include <xrpl/beast/container/detail/aged_container_iterator.h>

#include <boost/multi_index/sequenced_index.hpp>
#include <boost/multi_index_container.hpp>

#include <chrono>
#include <concepts>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace beast::detail {

/**
 * An element of an aged container: the value that the user sees, and the time of its last touch.
 *
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 */
template <bool IsMap, class Key, class T, class Clock>
struct AgedContainerElement
{
    using ValueType = std::conditional_t<IsMap, std::pair<Key const, T>, Key>;
    using TimePoint = AbstractClock<Clock>::time_point;

    /**
     * The types that AgedContainerIterator reads from the value type of the iterator it wraps.
     */
    struct Stashed
    {
        explicit Stashed() = default;

        using ValueType = AgedContainerElement::ValueType;
        using TimePoint = AgedContainerElement::TimePoint;
    };

    /**
     * @tparam Args The types of the constructor arguments of the value.
     * @param when The time of the element.
     * @param args The constructor arguments of the value.
     */
    template <class... Args>
    explicit AgedContainerElement(TimePoint const& when, Args&&... args)
        requires(std::is_constructible_v<ValueType, Args...>)
        : value(std::forward<Args>(args)...), when(when)
    {
    }

    // Boost.MultiIndex gives only const elements, and AgedContainerIterator sets the user's access.
    mutable ValueType value;
    mutable TimePoint when;
};

/**
 * Gets the key of an element, for the key index of the Boost.MultiIndex container.
 *
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 */
template <bool IsMap, class Key, class T, class Clock>
struct AgedContainerKeyOf
{
    // Required by Boost.MultiIndex.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using result_type = Key;

    /**
     * @param element The element.
     * @return The key of the element.
     */
    Key const&
    operator()(AgedContainerElement<IsMap, Key, T, Clock> const& element) const
    {
        return AgedAssociativeContainerExtractT<IsMap>()(element.value);
    }
};

/**
 * true if the functions of a key index accept a lookup key of another type than the key: the key
 * comparison declares is_transparent.
 *
 * @tparam Index The type of the key index.
 */
template <class Index>
constexpr bool kTakesOtherKeys = requires { typename Index::key_compare::is_transparent; };

/**
 * true if the functions of a hashed key index accept a lookup key of another type than the key:
 * the hash function and the key equality both declare is_transparent.
 *
 * @tparam Index The type of the key index.
 */
template <class Index>
    requires requires { typename Index::hasher; }
constexpr bool kTakesOtherKeys<Index> = requires {
    typename Index::hasher::is_transparent;
    typename Index::key_equal::is_transparent;
};

/**
 * States whether the target of an assignment takes the allocator of the other container.
 */
enum class PropagateAllocator : bool { No = false, Yes };

/**
 * The part of an aged container that does not depend on the kind of its key index.
 *
 * The elements are in a Boost.MultiIndex container with two indices: a sequence in the order of
 * the age of the elements, and the key index (a hash table or a tree).
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Allocator The allocator type.
 * @tparam KeyIndex The Boost.MultiIndex specifier of the key index.
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Allocator,
    class KeyIndex>
class AgedContainerBase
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
    using AllocatorType = Allocator;
    using Reference = ValueType&;
    using ConstReference = ValueType const&;
    using Pointer = std::allocator_traits<Allocator>::pointer;
    using ConstPointer = std::allocator_traits<Allocator>::const_pointer;

    // Introspection (for unit tests)
    using IsMultiType = std::integral_constant<bool, IsMulti>;
    using IsMapType = std::integral_constant<bool, IsMap>;

protected:
    using Element = AgedContainerElement<IsMap, Key, T, Clock>;
    using ContType = boost::multi_index_container<
        Element,
        // The age sequence is first so that Boost.MultiIndex frees the oldest node first.
        boost::multi_index::indexed_by<boost::multi_index::sequenced<>, KeyIndex>,
        typename std::allocator_traits<Allocator>::template rebind_alloc<Element>>;

    /**
     * The position of the age sequence in the index list of ContType.
     */
    static constexpr std::size_t kAgeIndex = 0;

    /**
     * The position of the key index in the index list of ContType.
     */
    static constexpr std::size_t kKeyIndex = 1;

    using KeyIndexType = ContType::template nth_index<kKeyIndex>::type;
    using ListType = ContType::template nth_index<kAgeIndex>::type;

    /**
     * true for the iterator types that can give the position of an element to erase or to touch.
     *
     * @tparam It The iterator type that an AgedContainerIterator wraps.
     */
    template <class It>
    static constexpr bool kIsIndexIterator = std::same_as<It, typename KeyIndexType::iterator> ||
        std::same_as<It, typename ListType::iterator>;

    /**
     * @param value A value.
     * @return The key of the value.
     */
    static Key const&
    keyOf(ValueType const& value)
    {
        return AgedAssociativeContainerExtractT<IsMap>()(value);
    }

    /**
     * Get the key that a lookup gives to the key index.
     *
     * A key of another type goes to the functions of the key index unchanged only if they declare
     * that they accept it. Otherwise the functions can give another result for the other type
     * than for the key, so the lookup converts it to the key type one time.
     *
     * @tparam K The type of the lookup key.
     * @param k The lookup key.
     * @return The lookup key, or its conversion to the key type.
     */
    template <class K>
    static std::conditional_t<std::same_as<K, Key> || kTakesOtherKeys<KeyIndexType>, K const&, Key>
    lookupKey(K const& k)
    {
        return k;
    }

    /**
     * @param cont The Boost.MultiIndex container that has the elements.
     * @param value The value of an element of that container.
     * @return The iterator of the key index to the element.
     */
    static KeyIndexType::iterator
    keyIteratorTo(ContType const& cont, ValueType const& value)
    {
        auto const& index = cont.template get<kKeyIndex>();
        if constexpr (std::is_standard_layout_v<Element>)
        {
            // The value is the first member, so it has the address of the element.
            return index.iterator_to(*reinterpret_cast<Element const*>(std::addressof(value)));
        }
        else
        {
            // Only an element with a standard layout has the address of its first member.
            auto range = index.equal_range(keyOf(value));
            while (range.first != range.second &&
                   std::addressof(range.first->value) != std::addressof(value))
            {
                ++range.first;
            }
            return range.first;
        }
    }

public:
    // A set iterator (IsMap==false) is always const
    // because the elements of a set are immutable.
    using Iterator = AgedContainerIterator<!IsMap, typename KeyIndexType::iterator>;
    using ConstIterator = AgedContainerIterator<true, typename KeyIndexType::iterator>;

    using InsertResult = std::conditional_t<IsMulti, Iterator, std::pair<Iterator, bool>>;

    //--------------------------------------------------------------------------
    //
    // Chronological ordered iterators
    //
    // "Memberspace"
    // http://accu.org/index.php/journals/1527
    //
    //--------------------------------------------------------------------------

    /**
     * Gives the elements in the order of their age, the oldest element first.
     */
    class ChronologicalT
    {
    public:
        // A set iterator (IsMap==false) is always const
        // because the elements of a set are immutable.
        using Iterator = AgedContainerIterator<!IsMap, typename ListType::iterator>;
        using ConstIterator = AgedContainerIterator<true, typename ListType::iterator>;
        using ReverseIterator = AgedContainerIterator<!IsMap, typename ListType::reverse_iterator>;
        using ConstReverseIterator =
            AgedContainerIterator<true, typename ListType::reverse_iterator>;

        /**
         * @return The iterator to the oldest element.
         */
        Iterator
        begin()
        {
            return Iterator(list().begin());
        }

        /**
         * @return The iterator to the oldest element.
         */
        ConstIterator
        begin() const
        {
            return ConstIterator(list().begin());
        }

        /**
         * @return The iterator to the oldest element.
         */
        ConstIterator
        cbegin() const
        {
            return ConstIterator(list().begin());
        }

        /**
         * @return The iterator after the newest element.
         */
        Iterator
        end()
        {
            return Iterator(list().end());
        }

        /**
         * @return The iterator after the newest element.
         */
        ConstIterator
        end() const
        {
            return ConstIterator(list().end());
        }

        /**
         * @return The iterator after the newest element.
         */
        ConstIterator
        cend() const
        {
            return ConstIterator(list().end());
        }

        /**
         * @return The reverse iterator to the newest element.
         */
        ReverseIterator
        rbegin()
        {
            return ReverseIterator(list().rbegin());
        }

        /**
         * @return The reverse iterator to the newest element.
         */
        ConstReverseIterator
        rbegin() const
        {
            return ConstReverseIterator(list().rbegin());
        }

        /**
         * @return The reverse iterator to the newest element.
         */
        ConstReverseIterator
        crbegin() const
        {
            return ConstReverseIterator(list().rbegin());
        }

        /**
         * @return The reverse iterator after the oldest element.
         */
        ReverseIterator
        rend()
        {
            return ReverseIterator(list().rend());
        }

        /**
         * @return The reverse iterator after the oldest element.
         */
        ConstReverseIterator
        rend() const
        {
            return ConstReverseIterator(list().rend());
        }

        /**
         * @return The reverse iterator after the oldest element.
         */
        ConstReverseIterator
        crend() const
        {
            return ConstReverseIterator(list().rend());
        }

        /**
         * @param value The value of an element of this container.
         * @return The iterator to the element.
         */
        Iterator
        iteratorTo(ValueType& value)
        {
            return Iterator(cont_.template project<kAgeIndex>(keyIteratorTo(cont_, value)));
        }

        /**
         * @param value The value of an element of this container.
         * @return The iterator to the element.
         */
        ConstIterator
        iteratorTo(ValueType const& value) const
        {
            return ConstIterator(cont_.template project<kAgeIndex>(keyIteratorTo(cont_, value)));
        }

        ChronologicalT(ChronologicalT const&) = delete;
        ChronologicalT(ChronologicalT&&) = delete;

    private:
        friend class AgedContainerBase;

        /**
         * @param args The constructor arguments of the indices.
         * @param alloc The allocator.
         */
        ChronologicalT(ContType::ctor_args_list const& args, Allocator const& alloc)
            : cont_(args, typename ContType::allocator_type(alloc))
        {
        }

        /**
         * @param cont The container to take the elements of.
         */
        explicit ChronologicalT(ContType&& cont) : cont_(std::move(cont))
        {
        }

        /**
         * @return The index that has the elements in the order of their age.
         */
        ListType const&
        list() const
        {
            return cont_.template get<kAgeIndex>();
        }

        // This memberspace owns the elements, because it has no pointer to the container.
        ContType cont_;
    } chronological;

    /**
     * @return The allocator.
     */
    AllocatorType
    getAllocator() const
    {
        return AllocatorType(cont().get_allocator());
    }

    /**
     * @return The clock that gives the time of an element.
     */
    ClockType&
    clock()
    {
        return clock_;
    }

    /**
     * @return The clock that gives the time of an element.
     */
    ClockType const&
    clock() const
    {
        return clock_;
    }

    //--------------------------------------------------------------------------
    //
    // Element access (maps)
    //
    //--------------------------------------------------------------------------

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The mapped value of the key.
     * @throws std::out_of_range if the container does not have the key.
     */
    template <class K>
    std::conditional_t<IsMap, T, void*>&
    at(K const& k)
        requires(IsMap && !IsMulti)
    {
        auto const iter = keyIndex().find(lookupKey(k));
        if (iter == keyIndex().end())
            throw std::out_of_range("key not found");
        return iter->value.second;
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The mapped value of the key.
     * @throws std::out_of_range if the container does not have the key.
     */
    template <class K>
    std::conditional_t<IsMap, T, void*> const&
    at(K const& k) const
        requires(IsMap && !IsMulti)
    {
        auto const iter = keyIndex().find(lookupKey(k));
        if (iter == keyIndex().end())
            throw std::out_of_range("key not found");
        return iter->value.second;
    }

    /**
     * @param key The key.
     * @return The mapped value of the key. A new element has a default mapped value.
     */
    std::conditional_t<IsMap, T, void*>&
    operator[](Key const& key)
        requires(IsMap && !IsMulti)
    {
        return subscript(key);
    }

    /**
     * @param key The key.
     * @return The mapped value of the key. A new element has a default mapped value.
     */
    std::conditional_t<IsMap, T, void*>&
    operator[](Key&& key)
        requires(IsMap && !IsMulti)
    {
        return subscript(std::move(key));
    }

    //--------------------------------------------------------------------------
    //
    // Iterators
    //
    //--------------------------------------------------------------------------

    /**
     * @return The iterator to the first element of the key index.
     */
    Iterator
    begin()
    {
        return Iterator(keyIndex().begin());
    }

    /**
     * @return The iterator to the first element of the key index.
     */
    ConstIterator
    begin() const
    {
        return ConstIterator(keyIndex().begin());
    }

    /**
     * @return The iterator to the first element of the key index.
     */
    ConstIterator
    cbegin() const
    {
        return ConstIterator(keyIndex().begin());
    }

    /**
     * @return The iterator after the last element of the key index.
     */
    Iterator
    end()
    {
        return Iterator(keyIndex().end());
    }

    /**
     * @return The iterator after the last element of the key index.
     */
    ConstIterator
    end() const
    {
        return ConstIterator(keyIndex().end());
    }

    /**
     * @return The iterator after the last element of the key index.
     */
    ConstIterator
    cend() const
    {
        return ConstIterator(keyIndex().end());
    }

    /**
     * @param value The value of an element of this container.
     * @return The iterator to the element.
     */
    Iterator
    iteratorTo(ValueType& value)
    {
        return Iterator(keyIteratorTo(cont(), value));
    }

    /**
     * @param value The value of an element of this container.
     * @return The iterator to the element.
     */
    ConstIterator
    iteratorTo(ValueType const& value) const
    {
        return ConstIterator(keyIteratorTo(cont(), value));
    }

    //--------------------------------------------------------------------------
    //
    // Capacity
    //
    //--------------------------------------------------------------------------

    /**
     * @return true if the container has no elements.
     */
    [[nodiscard]] bool
    empty() const noexcept
    {
        return cont().empty();
    }

    /**
     * @return The number of elements.
     */
    [[nodiscard]] SizeType
    size() const noexcept
    {
        return cont().size();
    }

    /**
     * @return The largest number of elements that the container can have.
     */
    [[nodiscard]] SizeType
    maxSize() const noexcept
    {
        return cont().max_size();
    }

    //--------------------------------------------------------------------------
    //
    // Modifiers
    //
    //--------------------------------------------------------------------------

    /**
     * Remove every element.
     */
    void
    clear()
    {
        cont().clear();
    }

    /**
     * Insert a copy of a value, with the time of the clock.
     *
     * @param value The value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    InsertResult
    insert(ValueType const& value)
    {
        return emplace(value);
    }

    /**
     * Insert a value of a set, with the time of the clock.
     *
     * @param value The value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    InsertResult
    insert(ValueType&& value)
        requires(!IsMap)
    {
        return emplace(std::move(value));
    }

    /**
     * Insert a copy of a value, with the time of the clock.
     *
     * @param hint The position before which the key index looks first, if the keys are unique.
     * @param value The value.
     * @return The iterator to the element with the key.
     */
    Iterator
    insert(ConstIterator hint, ValueType const& value)
    {
        return iteratorOf(emplaceHint(hint, value));
    }

    /**
     * Insert a value, with the time of the clock.
     *
     * @param hint The position before which the key index looks first, if the keys are unique.
     * @param value The value.
     * @return The iterator to the element with the key.
     */
    Iterator
    insert(ConstIterator hint, ValueType&& value)
    {
        return iteratorOf(emplaceHint(hint, std::move(value)));
    }

    /**
     * Insert a value of a map that is made from another type, with the time of the clock.
     *
     * @tparam P A type that can make a value.
     * @param value The source of the value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    template <class P>
    InsertResult
    insert(P&& value)
        requires(IsMap && std::is_constructible_v<ValueType, P&&>)
    {
        return emplace(std::forward<P>(value));
    }

    /**
     * Insert a value of a map that is made from another type, with the time of the clock.
     *
     * @tparam P A type that can make a value.
     * @param hint The position before which the key index looks first, if the keys are unique.
     * @param value The source of the value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    template <class P>
    InsertResult
    insert(ConstIterator hint, P&& value)
        requires(IsMap && std::is_constructible_v<ValueType, P&&>)
    {
        return emplaceHint(hint, std::forward<P>(value));
    }

    /**
     * Insert a copy of each value of a range, with the time of the clock.
     *
     * @tparam InputIt The iterator type of the range.
     * @param first The start of the range.
     * @param last The end of the range.
     */
    template <class InputIt>
    void
    insert(InputIt first, InputIt last)
    {
        if constexpr (
            std::forward_iterator<InputIt> &&
            requires(KeyIndexType& index, SizeType count) { index.reserve(count); })
        {
            keyIndex().reserve(size() + static_cast<SizeType>(std::distance(first, last)));
        }
        for (; first != last; ++first)
            insert(cend(), *first);
    }

    /**
     * Insert a copy of each value of a list, with the time of the clock.
     *
     * @param init The list.
     */
    void
    insert(std::initializer_list<ValueType> init)
    {
        insert(init.begin(), init.end());
    }

    /**
     * Insert a value that is made in its place, with the time of the clock.
     *
     * @tparam Args The types of the constructor arguments of the value.
     * @param args The constructor arguments of the value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    template <class... Args>
    InsertResult
    emplace(Args&&... args)
    {
        auto const result = keyIndex().emplace(clock().now(), std::forward<Args>(args)...);
        if constexpr (IsMulti)
        {
            return Iterator(result.first);
        }
        else
        {
            return {Iterator(result.first), result.second};
        }
    }

    /**
     * Insert a value that is made in its place, with the time of the clock.
     *
     * @tparam Args The types of the constructor arguments of the value.
     * @param hint The position before which the key index looks first, if the keys are unique.
     * @param args The constructor arguments of the value.
     * @return The iterator to the new element. If the keys are unique, a pair of the iterator to
     *         the element with the key, and true if the element is new.
     */
    template <class... Args>
    InsertResult
    emplaceHint(ConstIterator hint, Args&&... args)
    {
        if constexpr (IsMulti)
        {
            // A hint can put the element before the elements with the same key.
            return emplace(std::forward<Args>(args)...);
        }
        else
        {
            auto const before = size();
            auto const iter = keyIndex().emplace_hint(
                hint.iterator(), clock().now(), std::forward<Args>(args)...);
            return {Iterator(iter), size() != before};
        }
    }

    /**
     * Remove an element.
     *
     * @tparam IsConst true if the iterator gives const access.
     * @tparam OtherIterator The iterator type of the key index or of the age order.
     * @param pos The iterator to the element.
     * @return The iterator to the next element, in the order of the given iterator.
     */
    template <bool IsConst, class OtherIterator>
    AgedContainerIterator<false, OtherIterator>
    erase(AgedContainerIterator<IsConst, OtherIterator> pos)
        requires(kIsIndexIterator<OtherIterator>)
    {
        return AgedContainerIterator<false, OtherIterator>(
            indexOf<OtherIterator>().erase(pos.iterator()));
    }

    /**
     * Remove the elements of a range.
     *
     * @tparam IsConst true if the iterators give const access.
     * @tparam OtherIterator The iterator type of the key index or of the age order.
     * @param first The start of the range.
     * @param last The end of the range.
     * @return The end of the range.
     */
    template <bool IsConst, class OtherIterator>
    AgedContainerIterator<false, OtherIterator>
    erase(
        AgedContainerIterator<IsConst, OtherIterator> first,
        AgedContainerIterator<IsConst, OtherIterator> last)
        requires(kIsIndexIterator<OtherIterator>)
    {
        return AgedContainerIterator<false, OtherIterator>(
            indexOf<OtherIterator>().erase(first.iterator(), last.iterator()));
    }

    /**
     * Remove the elements that have a key.
     *
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The number of elements removed.
     */
    template <class K>
    SizeType
    erase(K const& k)
    {
        auto const range = keyIndex().equal_range(lookupKey(k));
        auto const count = static_cast<SizeType>(std::distance(range.first, range.second));
        keyIndex().erase(range.first, range.second);
        return count;
    }

    /**
     * Make an element the newest: set its time to the time of the clock.
     *
     * @tparam IsConst true if the iterator gives const access.
     * @tparam OtherIterator The iterator type of the key index or of the age order.
     * @param pos The iterator to the element.
     */
    template <bool IsConst, class OtherIterator>
    void
    touch(AgedContainerIterator<IsConst, OtherIterator> pos)
        requires(kIsIndexIterator<OtherIterator>)
    {
        touch(pos.iterator(), clock().now());
    }

    /**
     * Make the elements that have a key the newest: set their time to the time of the clock.
     *
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The number of elements touched.
     */
    template <class K>
    SizeType
    touch(K const& k)
    {
        auto const now = clock().now();
        auto const range = keyIndex().equal_range(lookupKey(k));
        SizeType count = 0;
        for (auto iter = range.first; iter != range.second; ++iter, ++count)
            touch(iter, now);
        return count;
    }

    //--------------------------------------------------------------------------
    //
    // Lookup
    //
    //--------------------------------------------------------------------------

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The number of elements that have the key.
     */
    template <class K>
    SizeType
    count(K const& k) const
    {
        return keyIndex().count(lookupKey(k));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The iterator to an element that has the key, or end() if there is none.
     */
    template <class K>
    Iterator
    find(K const& k)
    {
        return Iterator(keyIndex().find(lookupKey(k)));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The iterator to an element that has the key, or end() if there is none.
     */
    template <class K>
    ConstIterator
    find(K const& k) const
    {
        return ConstIterator(keyIndex().find(lookupKey(k)));
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The range of the elements that have the key.
     */
    template <class K>
    std::pair<Iterator, Iterator>
    equalRange(K const& k)
    {
        auto const range = keyIndex().equal_range(lookupKey(k));
        return {Iterator(range.first), Iterator(range.second)};
    }

    /**
     * @tparam K The key type, or a type that converts to it or that the key index accepts.
     * @param k The key.
     * @return The range of the elements that have the key.
     */
    template <class K>
    std::pair<ConstIterator, ConstIterator>
    equalRange(K const& k) const
    {
        auto const range = keyIndex().equal_range(lookupKey(k));
        return {ConstIterator(range.first), ConstIterator(range.second)};
    }

protected:
    /**
     * @param clock The clock that gives the time of an element.
     * @param args The constructor arguments of the indices.
     * @param alloc The allocator.
     */
    AgedContainerBase(
        ClockType& clock,
        ContType::ctor_args_list const& args,
        Allocator const& alloc)
        : chronological(args, alloc), clock_(clock)
    {
    }

    /**
     * Take the elements of another container, with their times and the order of their age.
     *
     * @param other The container to move from, which becomes empty.
     */
    AgedContainerBase(AgedContainerBase&& other)
        : chronological(std::move(other.chronological.cont_)), clock_(other.clock_)
    {
    }

    ~AgedContainerBase() = default;

    /**
     * @param keyArgs The constructor arguments of the key index.
     * @return The constructor arguments of the indices.
     */
    static ContType::ctor_args_list
    ctorArgs(KeyIndexType::ctor_args const& keyArgs)
    {
        using Args = ContType::ctor_args_list;
        using KeyArgs = Args::tail_type;
        return Args(
            typename ListType::ctor_args(), KeyArgs(keyArgs, typename KeyArgs::tail_type()));
    }

    /**
     * Exchange the elements, the clock and the functions of the key index with another container.
     *
     * Only the exchange of the functions of the key index can throw.
     *
     * @param other The other container.
     */
    void
    // NOLINTNEXTLINE(cppcoreguidelines-noexcept-swap, performance-noexcept-swap)
    swap(AgedContainerBase& other)
    {
        cont().swap(other.cont());
        std::swap(clock_, other.clock_);
    }

    /**
     * Take the elements, the clock, the functions of the key index and the allocator of a
     * temporary container.
     *
     * @param other The temporary container. Its allocator is the allocator that this container
     *              must have after the assignment.
     * @param propagate No if the allocator of the temporary container is a copy of the allocator
     *                  of this container.
     */
    void
    assign(AgedContainerBase& other, PropagateAllocator propagate)
    {
        using Traits = std::allocator_traits<typename ContType::allocator_type>;
        // A move assignment of Boost.MultiIndex takes the allocator only if the allocator
        // propagates on a move. A copy assignment takes an allocator that propagates on a copy,
        // which is the only other allocator that this container must take.
        if (Traits::propagate_on_container_move_assignment::value ||
            propagate == PropagateAllocator::No)
        {
            cont() = std::move(other.cont());
        }
        else
        {
            cont() = std::as_const(other.cont());
        }
        clock_ = other.clock_;
    }

    /**
     * @return The Boost.MultiIndex container that has the elements.
     */
    ContType&
    cont()
    {
        return chronological.cont_;
    }

    /**
     * @return The Boost.MultiIndex container that has the elements.
     */
    ContType const&
    cont() const
    {
        return chronological.cont_;
    }

    /**
     * @return The index that finds an element by its key.
     */
    KeyIndexType&
    keyIndex()
    {
        return cont().template get<kKeyIndex>();
    }

    /**
     * @return The index that finds an element by its key.
     */
    KeyIndexType const&
    keyIndex() const
    {
        return cont().template get<kKeyIndex>();
    }

    std::reference_wrapper<ClockType> clock_;

private:
    /**
     * @return The index that has the elements in the order of their age.
     */
    ListType&
    list()
    {
        return cont().template get<kAgeIndex>();
    }

    /**
     * @tparam It The iterator type of the key index or of the age order.
     * @return The index that has this iterator type.
     */
    template <class It>
    decltype(auto)
    indexOf()
    {
        if constexpr (std::same_as<It, typename ListType::iterator>)
        {
            return list();
        }
        else
        {
            return keyIndex();
        }
    }

    /**
     * @param result The result of an insertion.
     * @return The iterator to the element with the key.
     */
    static Iterator
    iteratorOf(InsertResult const& result)
    {
        if constexpr (IsMulti)
        {
            return result;
        }
        else
        {
            return result.first;
        }
    }

    /**
     * @tparam K The key type, as an lvalue or an rvalue.
     * @param key The key.
     * @return The mapped value of the key. A new element has a default mapped value.
     */
    template <class K>
    auto&
    subscript(K&& key)
    {
        auto iter = keyIndex().find(key);
        if (iter == keyIndex().end())
        {
            iter = keyIndex()
                       .emplace(
                           clock().now(),
                           std::piecewise_construct,
                           std::forward_as_tuple(std::forward<K>(key)),
                           std::forward_as_tuple())
                       .first;
        }
        return iter->value.second;
    }

    /**
     * Make an element the newest.
     *
     * @tparam IndexIterator The iterator type of the key index or of the age order.
     * @param pos The iterator to the element.
     * @param now The new time of the element.
     */
    template <class IndexIterator>
    void
    touch(IndexIterator pos, TimePoint const& now)
    {
        auto const iter = cont().template project<kAgeIndex>(pos);
        iter->when = now;
        list().relocate(list().end(), iter);
    }
};

}  // namespace beast::detail

namespace beast {

/**
 * Expire aged container items past the specified age.
 *
 * @tparam IsMulti true if more than one element can have the same key.
 * @tparam IsMap true if the value is a pair of a key and a mapped value.
 * @tparam Key The key type.
 * @tparam T The mapped type.
 * @tparam Clock The clock type.
 * @tparam Allocator The allocator type.
 * @tparam KeyIndex The Boost.MultiIndex specifier of the key index.
 * @tparam Rep The representation type of the age.
 * @tparam Period The period type of the age.
 * @param c The container.
 * @param age The age above which an element expires.
 * @return The number of elements removed.
 */
template <
    bool IsMulti,
    bool IsMap,
    class Key,
    class T,
    class Clock,
    class Allocator,
    class KeyIndex,
    class Rep,
    class Period>
std::size_t
expire(
    detail::AgedContainerBase<IsMulti, IsMap, Key, T, Clock, Allocator, KeyIndex>& c,
    std::chrono::duration<Rep, Period> const& age)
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
