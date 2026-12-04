#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
class OptionEntry : public SLEBase<ViewT, ltOPTION>
{
public:
    using Base = SLEBase<ViewT, ltOPTION>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit OptionEntry(
        AccountID const& issuer,
        Currency const& currency,
        std::uint64_t strike,
        std::uint32_t expiration,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::option(issuer, currency, strike, expiration), view, j)
    {
    }
};

using OptionEntryR = OptionEntry<ReadView>;
using OptionEntryW = OptionEntry<ApplyView>;

}  // namespace xrpl
