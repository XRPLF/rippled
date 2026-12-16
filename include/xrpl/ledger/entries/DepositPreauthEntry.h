#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/OwnedEntryOps.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>

#include <set>
#include <utility>
#include <vector>

namespace xrpl {

/**
 * A DepositPreauth is only in its owner's directory. Unlike most owned
 * entries, the root page is not kept when the directory empties.
 */
template <>
struct OwnedEntryTraits<ltDEPOSIT_PREAUTH> : OwnedEntryDefaults
{
    static std::vector<OwnerDir>
    dirs(STLedgerEntry const& sle)
    {
        return {{sle[sfAccount], sfOwnerNode, false}};
    }
};

template <typename ViewT>
class DepositPreauthEntry : public SLEBase<ViewT, ltDEPOSIT_PREAUTH>
{
public:
    using Base = SLEBase<ViewT, ltDEPOSIT_PREAUTH>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit DepositPreauthEntry(
        AccountID const& owner,
        AccountID const& preauthorized,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::depositPreauth(owner, preauthorized), view, j)
    {
    }

    explicit DepositPreauthEntry(
        AccountID const& owner,
        std::set<std::pair<AccountID, Slice>> const& authCreds,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::depositPreauth(owner, authCreds), view, j)
    {
    }

    explicit DepositPreauthEntry(
        UInt256 const& preauthID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::depositPreauth(preauthID), view, j)
    {
    }
};

using DepositPreauthEntryR = DepositPreauthEntry<ReadView>;
using DepositPreauthEntryW = DepositPreauthEntry<ApplyView>;

}  // namespace xrpl
