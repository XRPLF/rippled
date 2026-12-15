#pragma once

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/entries/AMMEntry.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

namespace xrpl {

/**
 * Check whether a step from src to dst is blocked by a freeze: a global
 * freeze on dst, a freeze or deep freeze on the trust line, or (with
 * fixFrozenLPTokenTransfer) a frozen asset of the AMM pool when dst is an
 * AMM account.
 *
 * @param view The view to read the ledger entries from.
 * @param src The account that sends.
 * @param dst The account that receives.
 * @param currency The currency of the trust line.
 * @return terNO_LINE if the step is frozen, tecINTERNAL if dst names an AMM
 *         that does not exist, tesSUCCESS otherwise.
 */
inline TER
checkFreeze(
    ReadView const& view,
    AccountID const& src,
    AccountID const& dst,
    Currency const& currency)
{
    XRPL_ASSERT(src != dst, "xrpl::checkFreeze : unequal input accounts");

    // check freeze
    if (auto const sle = AccountRootEntryR(dst, view))
    {
        if (sle->isFlag(lsfGlobalFreeze))
        {
            return terNO_LINE;
        }
    }

    if (auto const sle = view.read(keylet::trustLine(src, dst, currency)))
    {
        if (sle->isFlag((dst > src) ? lsfHighFreeze : lsfLowFreeze))
        {
            return terNO_LINE;
        }
        // Unlike normal freeze, a deep frozen trust line acts the same
        // regardless of which side froze it
        if (sle->isFlag(lsfHighDeepFreeze) || sle->isFlag(lsfLowDeepFreeze))
        {
            return terNO_LINE;
        }
    }

    if (view.rules().enabled(fixFrozenLPTokenTransfer))
    {
        if (auto const sleDst = AccountRootEntryR(dst, view);
            sleDst && sleDst->isFieldPresent(sfAMMID))
        {
            AMMEntryR const ammEntry(sleDst->at(sfAMMID), view);
            if (!ammEntry)
                return tecINTERNAL;  // LCOV_EXCL_LINE

            if (isLPTokenFrozen(view, src, ammEntry->at(sfAsset), ammEntry->at(sfAsset2)))
            {
                return terNO_LINE;
            }
        }
    }

    return tesSUCCESS;
}

inline TER
checkNoRipple(
    ReadView const& view,
    AccountID const& prev,
    AccountID const& cur,
    // This is the account whose constraints we are checking
    AccountID const& next,
    Currency const& currency,
    beast::Journal j)
{
    // fetch the ripple lines into and out of this node
    auto const sleIn = view.read(keylet::trustLine(prev, cur, currency));
    auto const sleOut = view.read(keylet::trustLine(cur, next, currency));

    if (!sleIn || !sleOut)
        return terNO_LINE;

    if (sleIn->isFlag((cur > prev) ? lsfHighNoRipple : lsfLowNoRipple) &&
        sleOut->isFlag((cur > next) ? lsfHighNoRipple : lsfLowNoRipple))
    {
        JLOG(j.info()) << "Path violates noRipple constraint between " << prev << ", " << cur
                       << " and " << next;

        return terNO_RIPPLE;
    }
    return tesSUCCESS;
}

}  // namespace xrpl
