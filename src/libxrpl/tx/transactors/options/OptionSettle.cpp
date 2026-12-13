#include <xrpl/tx/transactors/options/OptionSettle.h>
//
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/OptionHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <bit>
#include <cstdint>

namespace xrpl {

std::uint32_t
OptionSettle::getFlagsMask(PreflightContext const&)
{
    return tfOptionSettleMask;
}

NotTEC
OptionSettle::preflight(PreflightContext const& ctx)
{
    // Exactly one of tfExpire, tfClose and tfExercise must be set.
    std::uint32_t const flags = ctx.tx.getFlags();
    if (std::popcount(flags & (tfExpire | tfClose | tfExercise)) != 1)
    {
        JLOG(ctx.j.trace()) << "OptionSettle: Invalid flags set.";
        return temINVALID_FLAG;
    }

    return tesSUCCESS;
}

TER
OptionSettle::preclaim(PreclaimContext const& ctx)
{
    UInt256 const optionID = ctx.tx.getFieldH256(sfOptionID);
    if (!ctx.view.exists(keylet::unchecked(optionID)))
        return tecNO_ENTRY;

    UInt256 const offerID = ctx.tx.getFieldH256(sfOptionOfferID);
    auto const sleOffer = ctx.view.read(keylet::unchecked(offerID));
    if (!sleOffer)
    {
        JLOG(ctx.j.trace()) << "OptionSettle: Option offer not found.";
        return tecNO_TARGET;
    }

    auto const flags = ctx.tx.getFlags();

    // Only a buy offer can be exercised.
    if (((flags & (tfClose | tfExpire)) == 0u) && ((sleOffer->getFlags() & tfSell) != 0u))
    {
        JLOG(ctx.j.trace()) << "OptionSettle: Option offer is a sell offer.";
        return tecNO_PERMISSION;
    }

    if (sleOffer->getAccountID(sfOwner) != ctx.tx.getAccountID(sfAccount))
    {
        JLOG(ctx.j.trace()) << "OptionSettle: Option offer not owned by account.";
        return tecNO_PERMISSION;
    }

    return tesSUCCESS;
}

TER
OptionSettle::doApply()
{
    Sandbox sb(&ctx_.view());

    auto sleAccount = sb.peek(keylet::account(accountID_));
    if (!sleAccount)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const offerKeylet = keylet::optionOffer(ctx_.tx.getFieldH256(sfOptionOfferID));
    auto sleOffer = sb.peek(offerKeylet);
    if (!sleOffer)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const sleOption = sb.read(keylet::unchecked(ctx_.tx.getFieldH256(sfOptionID)));
    if (!sleOption)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    auto const flags = ctx_.tx.getFlags();

    // Expire on request or after the expiration.
    if (hasExpired(sb, sleOffer->getFieldU32(sfExpiration)) || ((flags & tfExpire) != 0u))
    {
        JLOG(j_.trace()) << "OptionSettle: Expire offer.";

        if (auto const ter = option::expireOffer(sb, sleOffer, j_); !isTesSuccess(ter))
            return ter;

        // The deletion is done again by Transactor for tecEXPIRED.
        sb.apply(ctx_.rawView());
        return tecEXPIRED;
    }

    STArray const sealedOptions = sleOffer->getFieldArray(sfSealedOptions);

    // An offer with no counterparty is only deleted.
    if (sealedOptions.empty())
    {
        if (auto const ter = option::deleteOffer(sb, sleOffer, j_); !isTesSuccess(ter))
            return ter;

        sb.apply(ctx_.rawView());
        return tesSUCCESS;
    }

    auto const optionFlags = sleOffer->getFlags();
    bool const isPut = (optionFlags & tfPut) != 0u;
    bool const isSell = (optionFlags & tfSell) != 0u;
    auto const issue = (*sleOption)[sfAsset].get<Issue>();
    STAmount const strikePrice = sleOption->getFieldAmount(sfStrikePrice);
    auto const strike = static_cast<std::int64_t>(Number(strikePrice));
    std::uint32_t const expiration = sleOffer->getFieldU32(sfExpiration);

    auto const slePair = sb.peek(keylet::optionPair(issue, strikePrice.get<Issue>()));
    if (!slePair)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    auto const pseudoAccount = slePair->getAccountID(sfAccount);

    if ((flags & tfClose) != 0u)
    {
        JLOG(j_.trace()) << "OptionSettle: Close offer.";

        if (auto const ter = option::closeOffer(
                sb,
                pseudoAccount,
                accountID_,
                offerKeylet,
                isPut,
                isSell,
                issue,
                strike,
                expiration,
                j_);
            !isTesSuccess(ter))
            return ter;

        sb.update(sleAccount);
        sb.apply(ctx_.rawView());
        return tesSUCCESS;
    }

    JLOG(j_.trace()) << "OptionSettle: Exercise offer.";

    if (auto const ter = option::exerciseOffer(
            sb,
            pseudoAccount,
            isPut,
            strikePrice,
            accountID_,
            sleAccount,
            issue,
            sealedOptions,
            j_);
        !isTesSuccess(ter))
        return ter;

    if (auto const ter = option::deleteOffer(sb, sleOffer, j_); !isTesSuccess(ter))
        return ter;

    sb.apply(ctx_.rawView());
    return tesSUCCESS;
}

void
OptionSettle::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet.
}

bool
OptionSettle::finalizeInvariants(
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
