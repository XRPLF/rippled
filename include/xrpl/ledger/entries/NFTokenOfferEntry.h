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

namespace xrpl {

template <typename ViewT>
class NFTokenOfferEntry : public SLEBase<ViewT, ltNFTOKEN_OFFER>
{
public:
    using Base = SLEBase<ViewT, ltNFTOKEN_OFFER>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit NFTokenOfferEntry(
        AccountID const& owner,
        SeqProxy const& seq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::nftokenOffer(owner, seq), view, j)
    {
    }

    explicit NFTokenOfferEntry(
        UInt256 const& offerID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::nftokenOffer(offerID), view, j)
    {
    }

    /**
     * Deletes this offer from the ledger.
     *
     * An offer is tracked in two separate places: the token's buy directory
     * (for a buy offer) or sell directory (for a sell offer), and the owner
     * directory of the account that placed it. This function unlinks the offer
     * from both, decreases the owner's reserve count, and erases the entry.
     * With EraseMode::Normal, the entry reports !exists() afterwards.
     *
     * @param eraseMode With EraseMode::Persistent, the erase survives a tec
     *        reset of the view.
     * @return true on success. false if the entry does not exist or if
     *         unlinking it from either directory fails.
     * @throws STObject::FieldErr if sfOwner, sfOwnerNode, sfNFTokenID, or
     *         sfNFTokenOfferNode is missing.
     */
    bool
    removeFromLedger(EraseMode eraseMode = EraseMode::Normal)
        requires Base::kIsWritable;
};

using NFTokenOfferEntryR = NFTokenOfferEntry<ReadView>;
using NFTokenOfferEntryW = NFTokenOfferEntry<ApplyView>;

}  // namespace xrpl
