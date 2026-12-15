#include <xrpl/ledger/entries/DIDEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/TER.h>

namespace xrpl {

template <typename ViewT>
TER
DIDEntry<ViewT>::addToLedger()
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();
    AccountID const owner = this->sleRef().at(sfAccount);

    AccountRootEntryW sleAccount(owner, view, j);
    if (!sleAccount)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::DIDEntry::addToLedger : owner account does not exist");
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Check reserve availability for new object creation
    {
        auto const balance = sleAccount->at(sfBalance)->xrp();
        auto const reserve = accountReserve(view, sleAccount.rawSle(), j, {.ownerCountDelta = 1});

        if (balance < reserve)
            return tecINSUFFICIENT_RESERVE;
    }

    this->insertIntoView();

    // Add ledger object to owner's page
    {
        auto page = view.dirInsert(keylet::ownerDir(owner), this->key(), describeOwnerDir(owner));
        if (!page)
            return tecDIR_FULL;  // LCOV_EXCL_LINE
        this->sleRef().at(sfOwnerNode) = *page;
    }
    increaseOwnerCount(view, sleAccount.mutableRawSle(), {}, 1, j);
    sleAccount.updateInView();

    return tesSUCCESS;
}

template <typename ViewT>
TER
DIDEntry<ViewT>::removeFromLedger()
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();
    AccountID const owner = this->sleRef().at(sfAccount);

    // Remove object from owner directory
    if (!view.dirRemove(keylet::ownerDir(owner), this->sleRef().at(sfOwnerNode), this->key(), true))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "DIDEntry::removeFromLedger: unable to delete DID from owner.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    AccountRootEntryW sleOwner(owner, view, j);
    if (!sleOwner)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::DIDEntry::removeFromLedger : owner account does not exist");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    decreaseOwnerCountForObject(view, sleOwner.mutableRawSle(), this->mutableRawSle(), 1, j);

    this->eraseFromView();
    return tesSUCCESS;
}

template class DIDEntry<ReadView>;
template class DIDEntry<ApplyView>;

}  // namespace xrpl
