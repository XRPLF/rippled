#include <xrpl/tx/transactors/payment_channel/PaymentChannelRotate.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/PaymentChannelHelpers.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

NotTEC
PaymentChannelRotate::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfChannel] == beast::kZero)
        return temMALFORMED;

    // The key types that PaymentChannelCreate takes.
    if (!enabledPublicKeyType(ctx.tx[sfPublicKey], ctx.rules))
        return temMALFORMED;

    return tesSUCCESS;
}

TER
PaymentChannelRotate::doApply()
{
    Keylet const k(ltPAYCHAN, ctx_.tx[sfChannel]);
    auto const slep = ctx_.view().peek(k);
    if (!slep)
        return tecNO_ENTRY;

    if (isChannelExpired(ctx_.view(), slep->at(~sfCancelAfter)) ||
        isChannelExpired(ctx_.view(), slep->at(~sfExpiration)))
    {
        return closeChannel(slep, ctx_.view(), k.key, ctx_.registry.get().getJournal("View"));
    }

    if (ctx_.tx[sfAccount] != slep->at(sfAccount))
        return tecNO_PERMISSION;

    Slice const newKey = ctx_.tx[sfPublicKey];
    Slice const oldKey = slep->at(sfPublicKey);
    if (newKey == oldKey)
        return tecDUPLICATE;

    // The entry holds one previous key. A second change waits until the
    // destination's time to claim with that key is over.
    if (slep->isFieldPresent(sfPreviousPublicKey) &&
        !isChannelExpired(ctx_.view(), slep->at(~sfPreviousKeyExpiration)))
        return tecTOO_SOON;

    // oldKey refers to the bytes of sfPublicKey, so that field is written last.
    slep->at(sfPreviousPublicKey) = oldKey;
    slep->at(sfPreviousKeyExpiration) = saturatingAdd(
        ctx_.view().rules(),
        ctx_.view().header().parentCloseTime.time_since_epoch().count(),
        slep->at(sfSettleDelay));
    slep->at(sfPublicKey) = newKey;
    ctx_.view().update(slep);

    return tesSUCCESS;
}

void
PaymentChannelRotate::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants: XRPNotCreated covers the channel's funds.
}

bool
PaymentChannelRotate::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    return true;
}

}  // namespace xrpl
