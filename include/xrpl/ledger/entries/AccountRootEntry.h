#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>

namespace xrpl {

/**
 * A signed change to the owner count and the account count of an account,
 * applied before a reserve is calculated.
 */
struct ReserveAdjustment
{
    std::int32_t ownerCountDelta = 0;
    std::int32_t accountCountDelta = 0;
};

template <typename ViewT>
class AccountRootEntry : public SLEBase<ViewT, ltACCOUNT_ROOT>
{
public:
    using Base = SLEBase<ViewT, ltACCOUNT_ROOT>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit AccountRootEntry(
        AccountID const& id,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::account(id), view, j)
    {
    }

    /**
     * Returns the account reserve, in drops.
     *
     * The reserve is calculated as:
     * (ownerCount + "sponsoring object count" - "sponsored object count" +
     * adj.ownerCountDelta) * increment + (1 if not sponsored account + sponsoringAccountCount +
     * adj.accountCountDelta) * "reserve base"
     *
     * @param adj Adjustment to the owner/account count (default: 0/0). Positive to add, negative
     * to subtract.
     * @return The account reserve amount in drops
     * @throws std::logic_error if this entry does not exist. The member also fails an assertion
     * first.
     */
    [[nodiscard]] XRPAmount
    reserve(ReserveAdjustment adj = {}) const;

    /**
     * Returns the number of objects for which this account pays the reserve (the owner count),
     * adjusted by ownerCountAdj. Objects that the account sponsors are added, and objects that
     * another account sponsors for it are subtracted. The result is clamped to the range of
     * std::uint32_t.
     *
     * @param ownerCountAdj Adjustment to the owner count (default: 0). Positive to add, negative
     * to subtract.
     * @return The adjusted owner count
     * @throws std::logic_error if this entry does not exist. The member also fails an assertion
     * first.
     */
    [[nodiscard]] std::uint32_t
    ownerCount(std::int32_t ownerCountAdj = 0) const;
};

using AccountRootEntryR = AccountRootEntry<ReadView>;
using AccountRootEntryW = AccountRootEntry<ApplyView>;

}  // namespace xrpl
