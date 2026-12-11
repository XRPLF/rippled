#include <xrpl/tx/transactors/options/OptionPairCreate.h>
//
#include <xrpl/basics/Log.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AMMCore.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>

#include <algorithm>
#include <memory>

namespace xrpl {

NotTEC
OptionPairCreate::preflight(PreflightContext const& ctx)
{
    Issue const issue = ctx.tx[sfAsset].get<Issue>();
    Issue const issue2 = ctx.tx[sfAsset2].get<Issue>();

    if (issue == issue2)
    {
        JLOG(ctx.j.debug()) << "OptionPairCreate: tokens can not have the same currency/issuer.";
        return temMALFORMED;
    }

    if (auto const err = invalidAMMAsset(issue))
    {
        JLOG(ctx.j.debug()) << "OptionPairCreate: invalid asset1.";
        return err;
    }

    if (auto const err = invalidAMMAsset(issue2))
    {
        JLOG(ctx.j.debug()) << "OptionPairCreate: invalid asset2.";
        return err;
    }

    return tesSUCCESS;
}

XRPAmount
OptionPairCreate::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    // The fee required for OptionPairCreate is one owner reserve.
    return calculateOwnerReserveFee(view, tx);
}

TER
OptionPairCreate::preclaim(PreclaimContext const& ctx)
{
    Issue const issue = ctx.tx[sfAsset].get<Issue>();
    Issue const issue2 = ctx.tx[sfAsset2].get<Issue>();

    if (ctx.view.exists(keylet::optionPair(issue, issue2)))
    {
        JLOG(ctx.j.debug()) << "OptionPairCreate: ltOPTION_PAIR already exists.";
        return tecDUPLICATE;
    }

    return tesSUCCESS;
}

TER
OptionPairCreate::doApply()
{
    Sandbox sb(&ctx_.view());

    Issue const issue = ctx_.tx[sfAsset].get<Issue>();
    Issue const issue2 = ctx_.tx[sfAsset2].get<Issue>();
    auto const optionPairKeylet = keylet::optionPair(issue, issue2);

    auto maybePseudo = createPseudoAccount(sb, optionPairKeylet.key, sfOptionPairID);
    if (!maybePseudo)
    {
        JLOG(j_.debug()) << "OptionPairCreate: failed to create the pseudo-account.";
        return maybePseudo.error();  // LCOV_EXCL_LINE
    }
    AccountID const pseudoId = (*maybePseudo)->at(sfAccount);

    auto pairSle = std::make_shared<SLE>(optionPairKeylet);
    pairSle->setAccountID(sfAccount, pseudoId);
    auto const& [minIssue, maxIssue] = std::minmax(issue, issue2);
    pairSle->setFieldIssue(sfAsset, STIssue{sfAsset, minIssue});
    pairSle->setFieldIssue(sfAsset2, STIssue{sfAsset2, maxIssue});

    // Link the pseudo-account and the OptionPair.
    auto const page =
        sb.dirInsert(keylet::ownerDir(pseudoId), pairSle->key(), describeOwnerDir(pseudoId));
    if (!page)
    {
        JLOG(j_.debug()) << "OptionPairCreate: failed to insert owner dir";
        return tecDIR_FULL;  // LCOV_EXCL_LINE
    }
    pairSle->setFieldU64(sfOwnerNode, *page);
    sb.insert(pairSle);

    sb.apply(ctx_.rawView());
    return tesSUCCESS;
}

void
OptionPairCreate::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet.
}

bool
OptionPairCreate::finalizeInvariants(
    STTx const&,
    TER,
    XRPAmount,
    ReadView const&,
    beast::Journal const&)
{
    // No transaction-specific invariants yet.
    return true;
}

}  // namespace xrpl
