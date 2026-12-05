#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>

#include <cstdint>

namespace xrpl {

template <typename ViewT>
class OptionPairEntry : public SLEBase<ViewT, ltOPTION_PAIR>
{
public:
    using Base = SLEBase<ViewT, ltOPTION_PAIR>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit OptionPairEntry(
        Asset const& asset,
        Asset const& asset2,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::optionPair(asset, asset2), view, j)
    {
    }
};

using OptionPairEntryR = OptionPairEntry<ReadView>;
using OptionPairEntryW = OptionPairEntry<ApplyView>;

}  // namespace xrpl
