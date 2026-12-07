#include <xrpl/tx/transactors/dex/AMMDelete.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/entries/AMMEntry.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

bool
AMMDelete::checkExtraFeatures(PreflightContext const& ctx)
{
    return ctx.rules.enabled(featureMPTokensV2) ||
        (!ctx.tx[sfAsset].holds<MPTIssue>() && !ctx.tx[sfAsset2].holds<MPTIssue>());
}

NotTEC
AMMDelete::preflight(PreflightContext const& ctx)
{
    return tesSUCCESS;
}

TER
AMMDelete::preclaim(PreclaimContext const& ctx)
{
    AMMEntryR const ammEntry(ctx.tx[sfAsset], ctx.tx[sfAsset2], ctx.view);
    if (!ammEntry)
    {
        JLOG(ctx.j.debug()) << "AMM Delete: Invalid asset pair.";
        return terNO_AMM;
    }

    auto const lpTokensBalance = ammEntry->at(sfLPTokenBalance);
    if (lpTokensBalance != beast::kZero)
        return tecAMM_NOT_EMPTY;

    return tesSUCCESS;
}

TER
AMMDelete::doApply()
{
    // This is the ledger view that we work against. Transactions are applied
    // as we go on processing transactions.
    Sandbox sb(&ctx_.view());

    AMMEntryW ammEntry(ctx_.tx[sfAsset], ctx_.tx[sfAsset2], sb, j_);
    if (!ammEntry)
    {
        // LCOV_EXCL_START
        JLOG(j_.error()) << "AMM Delete: AMM object does not exist " << ctx_.tx[sfAsset] << " "
                         << ctx_.tx[sfAsset2];
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const ter = ammEntry.deleteAccount();
    if (isTesSuccess(ter) || ter == tecINCOMPLETE)
        sb.apply(ctx_.rawView());

    return ter;
}

void
AMMDelete::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
AMMDelete::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

}  // namespace xrpl
