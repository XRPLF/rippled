#include <xrpl/ledger/entries/OracleEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/OracleHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STArray.h>  // IWYU pragma: keep
#include <xrpl/protocol/TER.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
std::uint32_t
OracleEntry<ViewT>::reserveCount() const
{
    return calculateOracleReserve(this->sleRef().getFieldArray(sfPriceDataSeries));
}

template <typename ViewT>
TER
OracleEntry<ViewT>::removeFromLedger()
    requires Base::kIsWritable
{
    if (!this->exists())
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::OracleEntry::removeFromLedger : entry does not exist");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto& view = this->applyView();
    AccountID const owner = this->sleRef().at(sfOwner);

    if (!view.dirRemove(keylet::ownerDir(owner), this->sleRef().at(sfOwnerNode), this->key(), true))
    {
        // LCOV_EXCL_START
        JLOG(this->journal().fatal())
            << "OracleEntry::removeFromLedger: Unable to delete Oracle from owner.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    AccountRootEntryW sleOwner{owner, view, this->journal()};
    if (!sleOwner)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::OracleEntry::removeFromLedger : owner does not exist");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    std::uint32_t const count = reserveCount();
    decreaseOwnerCountForObject(
        view, sleOwner.mutableRawSle(), this->mutableRawSle(), count, this->journal());
    this->eraseFromView();

    return tesSUCCESS;
}

template class OracleEntry<ReadView>;
template class OracleEntry<ApplyView>;

}  // namespace xrpl
