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
 * The PQPublicKey ledger entry of a key id: the published key that an
 * account reference names.
 */
template <typename ViewT>
class PQPublicKeyEntry : public SLEBase<ViewT, ltPQ_PUBLIC_KEY>
{
public:
    using Base = SLEBase<ViewT, ltPQ_PUBLIC_KEY>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit PQPublicKeyEntry(
        AccountID const& keyID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::pqPublicKey(keyID), view, j)
    {
    }
};

using PQPublicKeyEntryR = PQPublicKeyEntry<ReadView>;
using PQPublicKeyEntryW = PQPublicKeyEntry<ApplyView>;

}  // namespace xrpl
