#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>

namespace xrpl {

template <typename ViewT>
class OfferEntry : public SLEBase<ViewT, ltOFFER>
{
public:
    using Base = SLEBase<ViewT, ltOFFER>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit OfferEntry(
        AccountID const& id,
        SeqProxy const& seq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::offer(id, seq), view, j)
    {
    }

    explicit OfferEntry(
        UInt256 const& offerID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::offer(offerID), view, j)
    {
    }

    /**
     * Delete this offer from the ledger. Remove it from the owner directory,
     * the book directory, and any additional book directories. Decrease the
     * owner's owner count. Then erase the entry. Afterwards this entry is
     * empty.
     *
     * Requirements:
     *     The caller must have already checked permissions.
     *
     * @param eraseMode EraseMode::Persistent records the erase so that it
     *        survives a tec reset of the transaction. EraseMode::Normal does
     *        not.
     *
     * @return tesSUCCESS if the offer is deleted or this entry is already
     *         empty. tefBAD_LEDGER if a directory does not contain the offer.
     */
    // [[nodiscard]] // nodiscard commented out so Flow, BookTip and others compile.
    TER
    removeFromLedger(EraseMode eraseMode = EraseMode::Normal)
        requires Base::kIsWritable;
};

using OfferEntryR = OfferEntry<ReadView>;
using OfferEntryW = OfferEntry<ApplyView>;

}  // namespace xrpl
