#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>

namespace xrpl {

namespace detail {

template <class V, class N>
bool
internalDirNext(
    V& view,
    UInt256 const& root,
    std::shared_ptr<N>& page,
    unsigned int& index,
    UInt256& entry)
    requires(std::is_same_v<std::remove_cv_t<N>, SLE> && std::is_base_of_v<ReadView, V>)
{
    auto const& svIndexes = page->getFieldV256(sfIndexes);
    XRPL_ASSERT(index <= svIndexes.size(), "xrpl::detail::internalDirNext : index inside range");

    if (index >= svIndexes.size())
    {
        auto const next = page->getFieldU64(sfIndexNext);

        if (!next)
        {
            entry.zero();
            return false;
        }

        if constexpr (std::is_const_v<N>)
        {
            page = view.read(keylet::page(root, next));
        }
        else
        {
            page = view.peek(keylet::page(root, next));
        }

        XRPL_ASSERT(page, "xrpl::detail::internalDirNext : non-null root");

        if (!page)
            return false;

        index = 0;

        return internalDirNext(view, root, page, index, entry);
    }

    entry = svIndexes[index++];
    return true;
}

template <class V, class N>
bool
internalDirFirst(
    V& view,
    UInt256 const& root,
    std::shared_ptr<N>& page,
    unsigned int& index,
    UInt256& entry)
    requires(std::is_same_v<std::remove_cv_t<N>, SLE> && std::is_base_of_v<ReadView, V>)
{
    if constexpr (std::is_const_v<N>)
    {
        page = view.read(keylet::page(root));
    }
    else
    {
        page = view.peek(keylet::page(root));
    }

    if (!page)
        return false;

    index = 0;

    return internalDirNext(view, root, page, index, entry);
}

}  // namespace detail

/** @{ */
/**
 * Returns the first entry in the directory, advancing the index
 *
 * @deprecated These are legacy function that are considered deprecated
 *             and will soon be replaced with an iterator-based model
 *             that is easier to use. You should not use them in new code.
 *
 * @param view The view against which to operate
 * @param root The root (i.e. first page) of the directory to iterate
 * @param page The current page
 * @param index The index inside the current page
 * @param entry The entry at the current index
 *
 * @return true if the directory isn't empty; false otherwise
 */
bool
cdirFirst(
    ReadView const& view,
    UInt256 const& root,
    SLE::const_pointer& page,
    unsigned int& index,
    UInt256& entry);

bool
dirFirst(
    ApplyView& view,
    UInt256 const& root,
    SLE::pointer& page,
    unsigned int& index,
    UInt256& entry);
/** @} */

/** @{ */
/**
 * Returns the next entry in the directory, advancing the index
 *
 * @deprecated These are legacy function that are considered deprecated
 *             and will soon be replaced with an iterator-based model
 *             that is easier to use. You should not use them in new code.
 *
 * @param view The view against which to operate
 * @param root The root (i.e. first page) of the directory to iterate
 * @param page The current page
 * @param index The index inside the current page
 * @param entry The entry at the current index
 *
 * @return true if the directory isn't empty; false otherwise
 */
bool
cdirNext(
    ReadView const& view,
    UInt256 const& root,
    SLE::const_pointer& page,
    unsigned int& index,
    UInt256& entry);

bool
dirNext(
    ApplyView& view,
    UInt256 const& root,
    SLE::pointer& page,
    unsigned int& index,
    UInt256& entry);
/** @} */

/**
 * Iterate all items in the given directory.
 *
 * @param view The view to read.
 * @param root The root (first page) of the directory.
 * @param func Invoked with each item, in directory order.
 */
void
forEachItem(
    ReadView const& view,
    Keylet const& root,
    std::function<void(SLE::ConstRef)> const& func);

/**
 * Iterate the items after an item in the given directory.
 *
 * @param view The view to read.
 * @param root The root (first page) of the directory.
 * @param after The key of the item to start after, or zero to start at the
 *              first item.
 * @param hint The page of the directory that may hold `after`. If the hinted
 *             page does not hold `after`, the directory is scanned from the
 *             first page to find it. Ignored when `after` is zero.
 * @param limit The number of items for which `func` returns `true` after which
 *              iteration stops. Items for which `func` returns `false` do not
 *              count against it. A `limit` of zero behaves as one.
 * @param func Invoked with each item after `after`, in directory order.
 * @return `false` if `after` is non-zero and is not in the directory, or if
 *         `root` is not a directory; `true` otherwise.
 */
bool
forEachItemAfter(
    ReadView const& view,
    Keylet const& root,
    UInt256 const& after,
    std::uint64_t const hint,
    unsigned int limit,
    std::function<bool(SLE::ConstRef)> const& func);

/**
 * Iterate all items in an account's owner directory.
 *
 * @param view The view to read.
 * @param id The account whose owner directory is iterated.
 * @param func Invoked with each item, in directory order.
 */
inline void
forEachItem(
    ReadView const& view,
    AccountID const& id,
    std::function<void(SLE::ConstRef)> const& func)
{
    forEachItem(view, keylet::ownerDir(id), func);
}

/**
 * Iterate the items after an item in an account's owner directory.
 *
 * @param view The view to read.
 * @param id The account whose owner directory is iterated.
 * @param after The key of the item to start after, or zero to start at the
 *              first item.
 * @param hint The page of the owner directory that may hold `after`. If the
 *             hinted page does not hold `after`, the directory is scanned from
 *             the first page to find it. Ignored when `after` is zero.
 * @param limit The number of items for which `func` returns `true` after which
 *              iteration stops. Items for which `func` returns `false` do not
 *              count against it. A `limit` of zero behaves as one.
 * @param func Invoked with each item after `after`, in directory order.
 * @return `false` if `after` is non-zero and is not in the owner directory;
 *         `true` otherwise.
 */
inline bool
forEachItemAfter(
    ReadView const& view,
    AccountID const& id,
    UInt256 const& after,
    std::uint64_t const hint,
    unsigned int limit,
    std::function<bool(SLE::ConstRef)> const& func)
{
    return forEachItemAfter(view, keylet::ownerDir(id), after, hint, limit, func);
}

/**
 * Returns `true` if the directory is empty
 * @param k The keylet of the directory
 */
[[nodiscard]] bool
dirIsEmpty(ReadView const& view, Keylet const& k);

/**
 * Returns a function that sets the owner on a directory SLE
 */
[[nodiscard]] std::function<void(SLE::Ref)>
describeOwnerDir(AccountID const& account);

}  // namespace xrpl
