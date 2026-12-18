#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace xrpl {

/**
 * When, relative to the rest of a transactor's work, an owner directory is
 * unlinked. Some entries must leave one directory only after a token
 * transfer has run, because the transfer can add entries to that directory.
 */
enum class DirOrder { Early, Late };

/**
 * One owner directory that an owned ledger entry is linked into.
 */
struct OwnerDir
{
    AccountID owner;
    SF_UINT64 const& nodeField;  ///< Field on the entry that stores the page.
    bool keepRoot;               ///< Passed to ApplyView::dirRemove.
    DirOrder order = DirOrder::Early;
};

/**
 * Defaults for an owned entry type. A specialization of OwnedEntryTraits
 * derives from this and hides what it needs to change.
 */
struct OwnedEntryDefaults
{
    static constexpr bool kOwned = true;

    /**
     * Owner-count units the entry costs its owner.
     */
    static std::uint32_t
    ownerCount(STLedgerEntry const&)
    {
        return 1;
    }
};

/**
 * Describes an owned ledger entry type: one that is linked into one or more
 * owner directories and counts against an owner's reserve.
 *
 * A specialization derives from OwnedEntryDefaults and defines
 * `static std::vector<OwnerDir> dirs(STLedgerEntry const&)`, which lists the
 * directories the entry belongs in, computed from its fields. It may also hide
 * `ownerCount`. Types without a specialization are not owned; SLEBase::create()
 * and destroy() do not exist for them.
 */
template <LedgerEntryType T>
struct OwnedEntryTraits
{
};

template <LedgerEntryType T>
concept IsOwnedEntry = requires { requires OwnedEntryTraits<T>::kOwned; };

namespace detail {

/**
 * Links a new entry into its directories, then counts it for the owner. The
 * owner-count units are `reserve`. If `priorBalance` is
 * set, the owner's reserve is checked first.
 */
[[nodiscard]] TER
linkOwned(
    ApplyViewContext ctx,
    SLE::Ref sle,
    SLE::Ref ownerSle,
    std::vector<OwnerDir> const& dirs,
    std::uint32_t reserve,
    std::optional<XRPAmount> const& priorBalance,
    beast::Journal j);

/**
 * Removes an entry from its directories. Skips directories the entry has no page for.
 */
[[nodiscard]] TER
unlinkOwned(
    ApplyView& view,
    SLE::Ref sle,
    std::vector<OwnerDir> const& dirs,
    bool onlyOrder,
    DirOrder order,
    beast::Journal j);

/**
 * Gives the owner's (or the entry's sponsor's) reserve back, in `reserve` units.
 */
void
releaseOwned(
    ApplyView& view,
    SLE::Ref ownerSle,
    SLE::Ref sle,
    std::uint32_t reserve,
    beast::Journal j);

}  // namespace detail
}  // namespace xrpl
