#include <xrpl/tx/transactors/options/OptionCreate.h>
//
#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/Sandbox.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/OptionHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xrpl {

std::uint32_t
OptionCreate::getFlagsMask(PreflightContext const&)
{
    return tfOptionCreateMask;
}

NotTEC
OptionCreate::preflight(PreflightContext const& ctx)
{
    // The quantity must be a multiple of 100.
    std::uint32_t const quantity = ctx.tx[sfQuantity];
    if ((quantity % 100) != 0u)
    {
        JLOG(ctx.j.trace()) << "OptionCreate: Invalid quantity.";
        return temMALFORMED;
    }

    return tesSUCCESS;
}

TER
OptionCreate::preclaim(PreclaimContext const&)
{
    return tesSUCCESS;
}

TER
OptionCreate::doApply()
{
    Sandbox sb(&ctx_.view());

    auto const flags = ctx_.tx.getFlags();
    std::uint32_t const expiration = ctx_.tx[sfExpiration];
    STAmount const strikePrice = ctx_.tx[sfStrikePrice];
    auto const strike = static_cast<std::int64_t>(Number(strikePrice));
    Asset const asset = ctx_.tx[sfAsset].get<Issue>();
    Issue const issue = asset.get<Issue>();
    STAmount const premium = ctx_.tx.getFieldAmount(sfPremium);
    std::uint32_t const quantity = ctx_.tx.getFieldU32(sfQuantity);

    auto sleSource = sb.peek(keylet::account(accountID_));
    if (!sleSource)
        return terNO_ACCOUNT;  // LCOV_EXCL_LINE

    auto const slePair = sb.read(keylet::optionPair(issue, strikePrice.get<Issue>()));
    if (!slePair)
    {
        JLOG(j_.trace()) << "OptionCreate: OptionPair does not exist.";
        return tecNO_ENTRY;
    }

    auto const pseudoAccount = slePair->getAccountID(sfAccount);

    bool const isPut = (flags & tfPut) != 0u;
    bool const isMarket = (flags & tfMarket) != 0u;
    bool const isSell = (flags & tfSell) != 0u;

    auto const optionBookDirKeylet =
        keylet::optionBook(issue.account, issue.currency, strike, expiration);
    auto const optionOfferKeylet = keylet::optionOffer(accountID_, ctx_.tx.getSeqProxy().value());

    // Match the offer against the option book.
    std::vector<option::SealedOptionData> const sealedOptions = option::matchOptions(
        sb,
        issue,
        strike,
        expiration,
        isPut,
        isSell,
        quantity,
        accountID_,
        optionOfferKeylet.key,
        isMarket,
        premium);

    JLOG(j_.trace()) << "OptionCreate: Sealed Options: " << sealedOptions.size();

    std::uint32_t totalSealedQuantity = 0;
    for (auto const& sealedOption : sealedOptions)
        totalSealedQuantity += sealedOption.quantitySealed;

    std::uint32_t const openInterest = quantity - totalSealedQuantity;

    STAmount const quantityShares = STAmount(issue, quantity);
    STAmount const totalValue =
        mulRound(strikePrice, STAmount(strikePrice.asset(), quantity), strikePrice.asset(), false);

    auto const sealedPremium = [](option::SealedOptionData const& sealedOption) {
        return mulRound(
            sealedOption.premium,
            STAmount(sealedOption.premium.asset(), sealedOption.quantitySealed),
            sealedOption.premium.asset(),
            false);
    };

    if (!isSell)
    {
        // A buyer pays the premium to each matched seller.
        for (auto const& sealedOption : sealedOptions)
        {
            if (auto const ter = option::transferTokens(
                    sb, accountID_, sealedOption.account, sealedPremium(sealedOption), j_);
                !isTesSuccess(ter))
                return ter;
        }
    }
    else
    {
        // A seller locks the strike value for a put, or the asset for a call.
        if (auto const ter = option::lockTokens(
                sb,
                pseudoAccount,
                sleSource->getFieldAmount(sfBalance).xrp(),
                accountID_,
                isPut ? totalValue : quantityShares,
                j_);
            !isTesSuccess(ter))
            return ter;

        // A seller receives the premium from each matched buyer.
        for (auto const& sealedOption : sealedOptions)
        {
            if (auto const ter = option::transferTokens(
                    sb, sealedOption.account, accountID_, sealedPremium(sealedOption), j_);
                !isTesSuccess(ter))
                return ter;
        }
    }

    if (auto const ter = option::createOffer(
            sb,
            accountID_,
            optionOfferKeylet,
            flags,
            quantity,
            openInterest,
            premium,
            isSell,
            isPut ? totalValue : quantityShares,
            issue,
            strikePrice,
            strike,
            expiration,
            optionBookDirKeylet,
            sealedOptions,
            j_);
        !isTesSuccess(ter))
        return ter;

    // Create the Option series entry on first use.
    Keylet const optionKeylet = keylet::option(issue.account, issue.currency, strike, expiration);
    if (!sb.exists(optionKeylet))
    {
        auto const sleOption = std::make_shared<SLE>(optionKeylet);

        auto const newPage = sb.dirInsert(
            keylet::ownerDir(issue.account), optionKeylet, describeOwnerDir(issue.account));
        if (!newPage)
        {
            JLOG(j_.trace()) << "OptionCreate: failed to add Option to owner directory";
            return tecDIR_FULL;  // LCOV_EXCL_LINE
        }

        (*sleOption)[sfOwnerNode] = *newPage;
        (*sleOption)[sfStrikePrice] = strikePrice;
        (*sleOption)[sfAsset] = STIssue{sfAsset, asset};
        (*sleOption)[sfExpiration] = expiration;

        sb.insert(sleOption);
    }

    sb.update(sleSource);
    sb.apply(ctx_.rawView());
    return tesSUCCESS;
}

void
OptionCreate::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet.
}

bool
OptionCreate::finalizeInvariants(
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
