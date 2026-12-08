#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>

namespace xrpl {

template <typename ViewT>
class KEMPublicKeyEntry : public SLEBase<ViewT, ltKEM_PUBLIC_KEY>
{
public:
    using Base = SLEBase<ViewT, ltKEM_PUBLIC_KEY>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit KEMPublicKeyEntry(
        AccountID const& account,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::kemPublicKey(account), view, j)
    {
    }
};

using KEMPublicKeyEntryR = KEMPublicKeyEntry<ReadView>;
using KEMPublicKeyEntryW = KEMPublicKeyEntry<ApplyView>;

}  // namespace xrpl
