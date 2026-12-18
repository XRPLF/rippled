#include <xrpl/ledger/helpers/PaymentChannelHelpers.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/EscrowHelpers.h>
#include <xrpl/ledger/helpers/SponsorHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Concepts.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace xrpl {

NotTEC
checkTokenPayChanRules(Rules const& rules)
{
    if (!rules.enabled(featureTokenPaychan))
        return temBAD_AMOUNT;

    if (!rules.enabled(fixCleanup3_2_0) || !rules.enabled(fixTokenEscrowV1))
        return temDISABLED;

    return tesSUCCESS;
}

template <>
NotTEC
payChanAmountPreflightHelper<Issue>(STAmount const& amount)
{
    if (amount.native() || amount <= beast::kZero)
        return temBAD_AMOUNT;

    if (badCurrency() == amount.get<Issue>().currency)
        return temBAD_CURRENCY;

    return tesSUCCESS;
}

template <>
NotTEC
payChanAmountPreflightHelper<MPTIssue>(STAmount const& amount)
{
    if (amount.native() || amount <= beast::kZero)
        return temBAD_AMOUNT;

    return tesSUCCESS;
}

TER
payChanLockPrecisionHelper(
    ReadView const& view,
    AccountID const& account,
    STAmount const& amount,
    beast::Journal j)
{
    if (!amount.holds<Issue>())
        return tesSUCCESS;

    // The trust line debit rounds to the mantissa, so require an exact
    // difference rather than canAdd's relative tolerance.
    STAmount const spendable = accountHolds(
        view,
        account,
        amount.get<Issue>().currency,
        amount.getIssuer(),
        FreezeHandling::IgnoreFreeze,
        j);
    if (!isExactDifference(spendable, amount))
        return tecPRECISION_LOSS;

    return tesSUCCESS;
}

TER
closeChannel(
    SLE::Ref slep,
    ApplyViewContext ctx,
    UInt256 const& key,
    AccountID const& txAccount,
    XRPAmount submitterPreFeeBalance,
    beast::Journal j)
{
    ApplyView& view = ctx.view;
    AccountID const src = (*slep)[sfAccount];
    // Remove PayChan from owner directory
    {
        auto const page = (*slep)[sfOwnerNode];
        if (!view.dirRemove(keylet::ownerDir(src), page, key, true))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Could not remove paychan from src owner directory";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    // Remove PayChan from recipient's owner directory, if present.
    AccountID const dst = (*slep)[sfDestination];
    if (auto const page = (*slep)[~sfDestinationNode])
    {
        if (!view.dirRemove(keylet::ownerDir(dst), *page, key, true))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Could not remove paychan from dst owner directory";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    auto const sle = view.peek(keylet::account(src));
    if (!sle)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    // Release the channel's reserve first: a token refund can re-create a
    // holding the owner deleted while the channel was open.
    decreaseOwnerCountForObject(view, sle, slep, 1, j);

    XRPL_ASSERT(
        (*slep)[sfAmount] >= (*slep)[sfBalance], "xrpl::closeChannel : minimum channel amount");
    XRPL_ASSERT(
        isExactDifference((*slep)[sfAmount], (*slep)[sfBalance]),
        "xrpl::closeChannel : exact refund");

    auto const reqDelta = (*slep)[sfAmount] - (*slep)[sfBalance];
    auto const& issuer = reqDelta.getIssuer();

    // Only update the balance if there is a positive delta.
    if (reqDelta > beast::kZero)
    {
        if (isXRP(reqDelta))
        {
            (*sle)[sfBalance] = (*sle)[sfBalance] + reqDelta;
        }
        else
        {
            // An IOU refund needs no authorization check.
            if (reqDelta.holds<MPTIssue>())
            {
                if (auto const ret =
                        escrowUnlockPreclaimHelper<MPTIssue>(view, src, reqDelta, false);
                    !isTesSuccess(ret))
                    return ret;
            }

            // The refund returns value the source locked, so whoever closes
            // the channel, it re-creates the source's line and ignores the
            // source's limit, as the source's own close does. A refund
            // checks no reserve unless a reserve sponsor pays for the line.
            XRPAmount const srcBalance =
                src == txAccount ? submitterPreFeeBalance : sle->getFieldAmount(sfBalance).xrp();
            if (auto const ret = reqDelta.asset().visit([&]<typename T>(T const&) {
                    return escrowUnlockApplyHelper<T>(
                        ctx,
                        kParityRate,
                        sle,
                        srcBalance,
                        reqDelta,
                        issuer,
                        src,
                        src,
                        /*createAsset=*/true,
                        j,
                        std::nullopt,
                        getLedgerEntryReserveSponsor(view, slep));
                });
                !isTesSuccess(ret))
                return ret;
        }
    }

    // Remove PayChan from issuer's owner directory, if present.
    if (auto const optPage = (*slep)[~sfIssuerNode])
    {
        if (!view.dirRemove(keylet::ownerDir(issuer), *optPage, key, true))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Could not remove paychan from issuer owner directory";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    view.update(sle);

    // Remove PayChan from ledger
    view.erase(slep);
    return tesSUCCESS;
}

uint32_t
saturatingAdd(Rules const& rules, uint32_t const lhs, uint32_t const rhs)
{
    if (rules.enabled(fixCleanup3_2_0))
    {
        static constexpr auto kUint32Max =
            static_cast<uint64_t>(std::numeric_limits<uint32_t>::max());
        uint64_t const saturatedResult = std::min(uint64_t{lhs} + rhs, kUint32Max);
        return static_cast<uint32_t>(saturatedResult);
    }

    return lhs + rhs;
}

bool
isChannelExpired(ApplyView const& view, std::optional<uint32_t> timeField)
{
    if (!timeField)
        return false;
    if (view.rules().enabled(fixCleanup3_2_0))
        return after(view.header().parentCloseTime, *timeField);
    return view.header().parentCloseTime.time_since_epoch().count() >= *timeField;
}

}  // namespace xrpl
