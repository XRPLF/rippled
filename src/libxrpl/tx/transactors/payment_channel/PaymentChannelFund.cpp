#include <xrpl/tx/transactors/payment_channel/PaymentChannelFund.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/entries/PayChannelEntry.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/PaymentChannelHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/applySteps.h>

namespace xrpl {

TxConsequences
PaymentChannelFund::makeTxConsequences(PreflightContext const& ctx)
{
    return TxConsequences{ctx.tx, ctx.tx[sfAmount].xrp()};
}

NotTEC
PaymentChannelFund::preflight(PreflightContext const& ctx)
{
    if (ctx.rules.enabled(fixCleanup3_2_0) && ctx.tx[sfChannel] == beast::kZero)
        return temMALFORMED;

    if (!isXRP(ctx.tx[sfAmount]) || (ctx.tx[sfAmount] <= beast::kZero))
        return temBAD_AMOUNT;

    return tesSUCCESS;
}

TER
PaymentChannelFund::doApply()
{
    PayChannelEntryW payChan(
        Keylet(ltPAYCHAN, ctx_.tx[sfChannel]), ctx_.view(), ctx_.registry.get().getJournal("View"));
    if (!payChan)
        return tecNO_ENTRY;

    AccountID const src = (*payChan)[sfAccount];
    auto const txAccount = ctx_.tx[sfAccount];
    auto const curExpiration = (*payChan)[~sfExpiration];

    if (payChan.isExpired())
        return payChan.removeFromLedger();

    if (src != txAccount)
    {
        // only the owner can add funds or extend
        return tecNO_PERMISSION;
    }

    if (auto newExpiration = ctx_.tx[~sfExpiration])
    {
        auto minExpiration = saturatingAdd(
            ctx_.view().rules(),
            ctx_.view().header().parentCloseTime.time_since_epoch().count(),
            (*payChan)[sfSettleDelay]);
        if (curExpiration && *curExpiration < minExpiration)
            minExpiration = *curExpiration;

        if (*newExpiration < minExpiration)
        {
            return ctx_.view().rules().enabled(fixCleanup3_2_0) ? TER{tecNO_PERMISSION}
                                                                : TER{temBAD_EXPIRATION};
        }
        (*payChan)[~sfExpiration] = *newExpiration;
        payChan.updateInView();
    }

    auto sle = AccountRootEntryW(txAccount, ctx_.view());
    if (!sle)
        return tefINTERNAL;  // LCOV_EXCL_LINE

    {
        // Check reserve and funds availability
        STAmount const balance = (*sle)[sfBalance];
        // NOLINTNEXTLINE(readability-trailing-comma) fix-it drops comma after `{}`
        if (auto const ret = checkReserve(ctx_.getApplyViewContext(), sle, balance.xrp(), {}, j_);
            !isTesSuccess(ret))
            return ret;

        // After locking sfAmount in the channel, the source must still meet
        // its own reserve floor. We compare directly (rather than via
        // checkReserve) because that helper diverts to the sponsor's balance
        // when a sponsor is present and would ignore the source's post-lock
        // balance entirely. Funding an existing channel adds no owned object,
        // so there is no owner-count delta.
        if (balance < accountReserve(ctx_.view(), sle, j_) + ctx_.tx[sfAmount])
            return tecUNFUNDED;
    }

    // do not allow adding funds if dst does not exist
    if (AccountID const dst = (*payChan)[sfDestination];
        !AccountRootEntryR::exists(ctx_.view(), keylet::account(dst)))
    {
        return tecNO_DST;
    }

    (*payChan)[sfAmount] = (*payChan)[sfAmount] + ctx_.tx[sfAmount];
    payChan.updateInView();

    (*sle)[sfBalance] = (*sle)[sfBalance] - ctx_.tx[sfAmount];
    sle.updateInView();

    return tesSUCCESS;
}

void
PaymentChannelFund::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
PaymentChannelFund::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}
}  // namespace xrpl
