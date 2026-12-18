#include <xrpl/ledger/helpers/DirectoryHelpers.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>

#include <cstdint>
#include <functional>
namespace xrpl {

bool
dirFirst(
    ApplyView& view,
    UInt256 const& root,
    SLE::Pointer& page,
    unsigned int& index,
    UInt256& entry)
{
    return detail::internalDirFirst(view, root, page, index, entry);
}

bool
dirNext(
    ApplyView& view,
    UInt256 const& root,
    SLE::Pointer& page,
    unsigned int& index,
    UInt256& entry)
{
    return detail::internalDirNext(view, root, page, index, entry);
}

bool
cdirFirst(
    ReadView const& view,
    UInt256 const& root,
    SLE::ConstPointer& page,
    unsigned int& index,
    UInt256& entry)
{
    return detail::internalDirFirst(view, root, page, index, entry);
}

bool
cdirNext(
    ReadView const& view,
    UInt256 const& root,
    SLE::ConstPointer& page,
    unsigned int& index,
    UInt256& entry)
{
    return detail::internalDirNext(view, root, page, index, entry);
}

void
forEachItem(
    ReadView const& view,
    Keylet const& root,
    std::function<void(SLE::ConstRef)> const& func)
{
    XRPL_ASSERT(root.type == ltDIR_NODE, "xrpl::forEachItem : valid root type");

    if (root.type != ltDIR_NODE)
        return;

    bool const fixNullDirectoryEntries = view.rules().enabled(fixCleanup3_4_0);

    auto pos = root;

    while (true)
    {
        auto const sle = view.read(pos);
        if (!sle)
            return;
        for (auto const& key : sle->getFieldV256(sfIndexes))
        {
            auto const child = view.read(keylet::child(key));
            if (!child)
            {
                // LCOV_EXCL_START
                UNREACHABLE("xrpl::forEachItem : null child SLE");
                // LCOV_EXCL_STOP
                if (fixNullDirectoryEntries)
                    continue;
            }
            func(child);
        }
        auto const next = sle->getFieldU64(sfIndexNext);
        if (next == 0u)
            return;
        pos = keylet::page(root, next);
    }
}

bool
forEachItemAfter(
    ReadView const& view,
    Keylet const& root,
    UInt256 const& after,
    std::uint64_t const hint,
    unsigned int limit,
    std::function<bool(SLE::ConstRef)> const& func)
{
    XRPL_ASSERT(root.type == ltDIR_NODE, "xrpl::forEachItemAfter : valid root type");

    if (root.type != ltDIR_NODE)
        return false;

    bool const fixNullDirectoryEntries = view.rules().enabled(fixCleanup3_4_0);

    auto currentIndex = root;

    // If startAfter is not zero try jumping to that page using the hint
    if (after.isNonZero())
    {
        auto const hintIndex = keylet::page(root, hint);

        if (auto const hintDir = view.read(hintIndex))
        {
            for (auto const& key : hintDir->getFieldV256(sfIndexes))
            {
                if (key == after)
                {
                    // We found the hint, we can start here
                    currentIndex = hintIndex;
                    break;
                }
            }
        }

        bool found = false;
        for (;;)
        {
            auto const ownerDir = view.read(currentIndex);
            if (!ownerDir)
                return found;
            for (auto const& key : ownerDir->getFieldV256(sfIndexes))
            {
                if (!found)
                {
                    if (key == after)
                        found = true;
                }
                else
                {
                    auto const sle = view.read(keylet::child(key));
                    if (!sle)
                    {
                        // LCOV_EXCL_START
                        UNREACHABLE("xrpl::forEachItemAfter : null child SLE");
                        // LCOV_EXCL_STOP
                        if (fixNullDirectoryEntries)
                            continue;
                    }
                    if (func(sle) && limit-- <= 1)
                        return found;
                }
            }

            auto const uNodeNext = ownerDir->getFieldU64(sfIndexNext);
            if (uNodeNext == 0)
                return found;
            currentIndex = keylet::page(root, uNodeNext);
        }
    }
    else
    {
        for (;;)
        {
            auto const ownerDir = view.read(currentIndex);
            if (!ownerDir)
                return true;
            for (auto const& key : ownerDir->getFieldV256(sfIndexes))
            {
                auto const sle = view.read(keylet::child(key));
                if (!sle)
                {
                    // LCOV_EXCL_START
                    UNREACHABLE("xrpl::forEachItemAfter : null child SLE");
                    // LCOV_EXCL_STOP
                    if (fixNullDirectoryEntries)
                        continue;
                }
                if (func(sle) && limit-- <= 1)
                    return true;
            }
            auto const uNodeNext = ownerDir->getFieldU64(sfIndexNext);
            if (uNodeNext == 0)
                return true;
            currentIndex = keylet::page(root, uNodeNext);
        }
    }
}

bool
dirIsEmpty(ReadView const& view, Keylet const& k)
{
    auto const sleNode = view.read(k);
    if (!sleNode)
        return true;
    if (!sleNode->getFieldV256(sfIndexes).empty())
        return false;
    // The first page of a directory may legitimately be empty even if there
    // are other pages (the first page is the anchor page) so check to see if
    // there is another page. If there is, the directory isn't empty.
    return sleNode->getFieldU64(sfIndexNext) == 0;
}

std::function<void(SLE::Ref)>
describeOwnerDir(AccountID const& account)
{
    return [account](SLE::Ref sle) { (*sle)[sfOwner] = account; };
}

}  // namespace xrpl
