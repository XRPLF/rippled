#include <xrpl/ledger/entries/PayChannelEntry.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <optional>

namespace xrpl {

template <typename ViewT>
TER
PayChannelEntry<ViewT>::removeFromLedger()
    requires Base::kIsWritable
{
    auto& view = this->applyView();
    auto const j = this->journal();

    AccountID const src = this->sleRef().at(sfAccount);

    // Remove the PayChan from the source's owner directory.
    if (!view.dirRemove(keylet::ownerDir(src), this->sleRef().at(sfOwnerNode), this->key(), true))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "PayChannelEntry::removeFromLedger: could not remove paychan from src "
                           "owner directory";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    // Remove the PayChan from the recipient's owner directory, if present.
    if (auto const page = this->sleRef().at(~sfDestinationNode))
    {
        auto const dst = this->sleRef().at(sfDestination);
        if (!view.dirRemove(keylet::ownerDir(dst), *page, this->key(), true))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "PayChannelEntry::removeFromLedger: could not remove paychan from "
                               "dst owner directory";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    // Transfer the amount back to the owner and decrement the owner count.
    AccountRootEntryW srcAccount(src, view, j);
    if (!srcAccount)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::PayChannelEntry::removeFromLedger : source account missing");
        return tefINTERNAL;
        // LCOV_EXCL_STOP
    }

    XRPL_ASSERT(
        this->sleRef().at(sfAmount) >= this->sleRef().at(sfBalance),
        "xrpl::PayChannelEntry::removeFromLedger : minimum channel amount");
    srcAccount->at(sfBalance) =
        srcAccount->at(sfBalance) + this->sleRef().at(sfAmount) - this->sleRef().at(sfBalance);
    decreaseOwnerCountForObject(view, srcAccount.mutableRawSle(), this->mutableRawSle(), 1, j);
    srcAccount.updateInView();

    // Remove the PayChan from the ledger.
    this->eraseFromView();
    return tesSUCCESS;
}

template <typename ViewT>
bool
PayChannelEntry<ViewT>::isPast(std::optional<std::uint32_t> timeField) const
{
    if (!timeField)
        return false;
    auto const& view = this->readView();
    if (view.rules().enabled(fixCleanup3_2_0))
        return after(view.header().parentCloseTime, *timeField);
    return view.header().parentCloseTime.time_since_epoch().count() >= *timeField;
}

template <typename ViewT>
bool
PayChannelEntry<ViewT>::isExpired() const
{
    return isPast(this->sleRef().at(~sfCancelAfter)) || isPast(this->sleRef().at(~sfExpiration));
}

template class PayChannelEntry<ReadView>;
template class PayChannelEntry<ApplyView>;

}  // namespace xrpl
