#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/OwnedEntryOps.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/ledger/helpers/EscrowHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>

#include <vector>

namespace xrpl {

/**
 * An escrow is in its owner's directory and its destination's (unless a
 * self-send). A token escrow is also in the issuer's, to track the total
 * locked balance; the issuer's is unlinked last because delivering the funds
 * can add entries to it. MPT escrows are not in the issuer's: the locked
 * balance is on the MPTokenIssuance.
 */
template <>
struct OwnedEntryTraits<ltESCROW> : OwnedEntryDefaults
{
    /**
     * One increment per started 500 bytes of bytecode, or one if there is none.
     */
    static std::uint32_t
    ownerCount(STLedgerEntry const& sle)
    {
        return static_cast<std::uint32_t>(calculateAdditionalReserve(sle[~sfBytecode]));
    }

    static std::vector<OwnerDir>
    dirs(STLedgerEntry const& sle)
    {
        AccountID const account = sle[sfAccount];
        AccountID const dest = sle[sfDestination];
        STAmount const amount = sle.getFieldAmount(sfAmount);

        std::vector<OwnerDir> result;
        result.push_back({account, sfOwnerNode, true});
        if (dest != account)
            result.push_back({dest, sfDestinationNode, true});
        AccountID const issuer = amount.getIssuer();
        if (!isXRP(amount) && issuer != account && issuer != dest && !amount.holds<MPTIssue>())
            result.push_back({issuer, sfIssuerNode, true, DirOrder::Late});
        return result;
    }
};

template <typename ViewT>
class EscrowEntry : public SLEBase<ViewT, ltESCROW>
{
public:
    using Base = SLEBase<ViewT, ltESCROW>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit EscrowEntry(
        AccountID const& src,
        SeqProxy const& seq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::escrow(src, seq), view, j)
    {
    }
};

using EscrowEntryR = EscrowEntry<ReadView>;
using EscrowEntryW = EscrowEntry<ApplyView>;

}  // namespace xrpl
