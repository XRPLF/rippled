#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SeqProxy.h>

namespace xrpl {

template <typename ViewT>
class TicketEntry : public SLEBase<ViewT, ltTICKET>
{
public:
    using Base = SLEBase<ViewT, ltTICKET>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit TicketEntry(
        AccountID const& id,
        SeqProxy const& ticketSeq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::ticket(id, ticketSeq), view, j)
    {
    }

    explicit TicketEntry(
        UInt256 const& ticketID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::ticket(ticketID), view, j)
    {
    }

    /**
     * Builds an entry for a ticket that does not exist yet, holding a fresh
     * SLE, without looking the key up in the view. Insert it with
     * insertIntoView().
     *
     * @param id The account that owns the ticket.
     * @param ticketSeq The ticket sequence. Callers use sequences that the
     *        transaction has just consumed.
     * @param view The view to insert the ticket into.
     * @param j The journal for log output.
     * @return An entry that is not in the ledger yet. The caller must set its
     *         ledger fields before calling insertIntoView().
     *
     * @pre The ticket for (@p id, @p ticketSeq) is not in @p view.
     */
    [[nodiscard]] static TicketEntry
    makeNew(
        AccountID const& id,
        SeqProxy const& ticketSeq,
        ApplyView& view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        requires Base::kIsWritable
    {
        return TicketEntry(typename Base::NewEntryTag{}, keylet::ticket(id, ticketSeq), view, j);
    }

private:
    TicketEntry(Base::NewEntryTag tag, Keylet const& key, ApplyView& view, beast::Journal j)
        requires Base::kIsWritable
        : Base(tag, key, view, j)
    {
    }
};

using TicketEntryR = TicketEntry<ReadView>;
using TicketEntryW = TicketEntry<ApplyView>;

}  // namespace xrpl
