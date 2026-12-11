#include <xrpl/ledger/helpers/OfferHelpers.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>  // IWYU pragma: keep
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>  // IWYU pragma: keep
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TER.h>

namespace xrpl {

TER
offerDelete(ApplyView& view, SLE::Ref sle, beast::Journal j, OfferDeleteOptions options)
{
    if (!sle)
        return tesSUCCESS;
    auto const offerIndex = sle->key();
    auto const owner = sle->getAccountID(sfAccount);

    // Detect legacy directories.
    UInt256 const uDirectory = sle->getFieldH256(sfBookDirectory);

    if (!view.dirRemove(keylet::ownerDir(owner), sle->getFieldU64(sfOwnerNode), offerIndex, false))
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    if (!view.dirRemove(keylet::page(uDirectory), sle->getFieldU64(sfBookNode), offerIndex, false))
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    if (sle->isFieldPresent(sfAdditionalBooks))
    {
        XRPL_ASSERT(
            sle->isFlag(lsfHybrid) && sle->isFieldPresent(sfDomainID),
            "xrpl::offerDelete : should be a hybrid domain offer");

        auto const& additionalBookDirs = sle->getFieldArray(sfAdditionalBooks);

        for (auto const& bookDir : additionalBookDirs)
        {
            auto const& dirIndex = bookDir.getFieldH256(sfBookDirectory);
            auto const& dirNode = bookDir.getFieldU64(sfBookNode);

            if (!view.dirRemove(keylet::page(dirIndex), dirNode, offerIndex, false))
            {
                return tefBAD_LEDGER;  // LCOV_EXCL_LINE
            }
        }
    }

    decreaseOwnerCountForObject(view, owner, sle, 1, j);

    if (options.eraseMode == EraseMode::Persistent)
    {
        view.erasePersistent(sle);
    }
    else
    {
        view.erase(sle);
    }

    return tesSUCCESS;
}

TER
offerRemoveFromDomainBook(ApplyView& view, SLE::Ref sle)
{
    XRPL_ASSERT(sle && sle->getType() == ltOFFER, "xrpl::offerRemoveFromDomainBook : valid offer");
    if (!sle || sle->getType() != ltOFFER)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    // A malformed hybrid offer can reach here from a domain book walk.
    if (!sle->isFlag(lsfHybrid) || !sle->isFieldPresent(sfDomainID) ||
        !sle->isFieldPresent(sfAdditionalBooks) ||
        sle->getFieldArray(sfAdditionalBooks).size() != 1)
    {
        return tefINTERNAL;
    }

    if (!view.dirRemove(
            keylet::page(sle->getFieldH256(sfBookDirectory)),
            sle->getFieldU64(sfBookNode),
            sle->key(),
            false))
    {
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    }

    STObject const openBook = sle->getFieldArray(sfAdditionalBooks)[0];
    sle->setFieldH256(sfBookDirectory, openBook.getFieldH256(sfBookDirectory));
    sle->setFieldU64(sfBookNode, openBook.getFieldU64(sfBookNode));
    sle->makeFieldAbsent(sfAdditionalBooks);
    sle->makeFieldAbsent(sfDomainID);
    sle->clearFlag(lsfHybrid);
    view.update(sle);

    return tesSUCCESS;
}

TER
offerMoveToOpenBook(ApplyView& view, UInt256 const& offerIndex)
{
    auto const sle = view.peek(keylet::offer(offerIndex));
    if (!sle || !sle->isFlag(lsfHybrid) || !sle->isFieldPresent(sfDomainID))
        return tesSUCCESS;

    return offerRemoveFromDomainBook(view, sle);
}

}  // namespace xrpl
