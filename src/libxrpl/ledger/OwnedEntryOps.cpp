#include <xrpl/ledger/entries/OwnedEntryOps.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/protocol/Indexes.h>

namespace xrpl::detail {

TER
linkOwned(
    ApplyViewContext ctx,
    SLE::Ref sle,
    SLE::Ref ownerSle,
    std::vector<OwnerDir> const& dirs,
    std::uint32_t reserve,
    std::optional<XRPAmount> const& priorBalance,
    beast::Journal j)
{
    if (priorBalance)
    {
        if (auto const ter = checkReserve(
                ctx,
                ownerSle,
                *priorBalance,
                {.ownerCountDelta = static_cast<std::int32_t>(reserve)},
                j);
            !isTesSuccess(ter))
            return ter;
    }

    ctx.view.insert(sle);
    Keylet const entryKeylet(sle->getType(), sle->key());
    for (auto const& dir : dirs)
    {
        auto const page = ctx.view.dirInsert(
            keylet::ownerDir(dir.owner), entryKeylet, describeOwnerDir(dir.owner));
        if (!page)
            return tecDIR_FULL;  // LCOV_EXCL_LINE
        sle->setFieldU64(dir.nodeField, *page);
    }

    increaseOwnerCount(ctx, ownerSle, reserve, j);
    addSponsorToLedgerEntry(ctx, sle);
    return tesSUCCESS;
}

TER
unlinkOwned(
    ApplyView& view,
    SLE::Ref sle,
    std::vector<OwnerDir> const& dirs,
    bool onlyOrder,
    DirOrder order,
    beast::Journal j)
{
    for (auto const& dir : dirs)
    {
        if (onlyOrder && dir.order != order)
            continue;
        if (!sle->isFieldPresent(dir.nodeField))
            continue;
        if (!view.dirRemove(
                keylet::ownerDir(dir.owner),
                sle->getFieldU64(dir.nodeField),
                sle->key(),
                dir.keepRoot))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Unable to remove entry from owner directory.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }
    return tesSUCCESS;
}

void
releaseOwned(
    ApplyView& view,
    SLE::Ref ownerSle,
    SLE::Ref sle,
    std::uint32_t reserve,
    beast::Journal j)
{
    decreaseOwnerCountForObject(view, ownerSle, sle, reserve, j);
}

}  // namespace xrpl::detail
