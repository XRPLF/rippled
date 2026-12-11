#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>

namespace xrpl {

/**
 * The PublishedKey ledger entry of a key id: the published UOV key that an
 * account reference names.
 */
template <typename ViewT>
class PublishedKeyEntry : public SLEBase<ViewT, ltPUBLISHED_KEY>
{
public:
    using Base = SLEBase<ViewT, ltPUBLISHED_KEY>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit PublishedKeyEntry(
        AccountID const& keyID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::publishedKey(keyID), view, j)
    {
    }
};

using PublishedKeyEntryR = PublishedKeyEntry<ReadView>;
using PublishedKeyEntryW = PublishedKeyEntry<ApplyView>;

}  // namespace xrpl
