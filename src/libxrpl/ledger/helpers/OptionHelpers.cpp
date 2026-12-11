#include <xrpl/ledger/helpers/OptionHelpers.h>
//
#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STIssue.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TxFlags.h>

#include <algorithm>
#include <map>
#include <memory>
#include <utility>

namespace xrpl::option {

namespace {

STObject
makeSealedOption(AccountID const& owner, UInt256 const& offerID, std::uint32_t quantity)
{
    STObject sealedOption = STObject::makeInnerObject(sfSealedOption);
    sealedOption.setAccountID(sfOwner, owner);
    sealedOption.setFieldH256(sfOptionOfferID, offerID);
    sealedOption.setFieldU32(sfQuantity, quantity);
    return sealedOption;
}

// Return the sealed options of an offer without those that name offerID.
STArray
withoutSealedOption(STArray const& sealedOptions, UInt256 const& offerID)
{
    STArray result;
    for (auto const& sealedOption : sealedOptions)
    {
        if (!sealedOption.isFieldPresent(sfOptionOfferID) ||
            sealedOption.getFieldH256(sfOptionOfferID) != offerID)
            result.push_back(sealedOption);
    }
    return result;
}

}  // namespace

std::vector<SealedOptionData>
matchOptions(
    ApplyView& view,
    Issue const& issue,
    std::uint64_t strike,
    std::uint32_t expiration,
    bool isPut,
    bool isSell,
    std::uint32_t desiredQuantity,
    AccountID const& account,
    UInt256 const& optionIndex,
    bool isMarketOrder,
    STAmount const& limitPrice)
{
    UInt256 const bookBase = getOptionBookBase(issue.account, issue.currency, strike, expiration);
    UInt256 const bookEnd = getQualityNext(bookBase);

    auto key = view.succ(bookBase, bookEnd);
    if (!key)
        return {};

    std::vector<SealedOptionData> sealedOptions;
    std::uint32_t totalSealedQuantity = 0;

    while (key)
    {
        SLE::const_pointer offerDir = view.read(keylet::page(*key));
        if (!offerDir)
            break;

        UInt256 offerIndex;
        unsigned int bookEntry = 0;

        if (!cdirFirst(view, offerDir->key(), offerDir, bookEntry, offerIndex))
        {
            key = view.succ(offerDir->key(), bookEnd);
            continue;
        }

        do
        {
            auto sleItem = view.peek(keylet::child(offerIndex));
            if (!sleItem)
                continue;

            // Skip offers with no open interest.
            if (sleItem->getFieldU32(sfOpenInterest) == 0)
                continue;

            auto const flags = sleItem->getFlags();

            // Match the option type.
            bool const offerPut = (flags & tfPut) != 0u;
            if (isPut && !offerPut)
                continue;

            // Match the opposite side.
            bool const offerSell = (flags & tfSell) != 0u;
            if (isSell && offerSell)
                continue;

            STAmount const offerPremium = sleItem->getFieldAmount(sfPremium);

            if (!isMarketOrder)
            {
                if (isSell)
                {
                    if (offerPremium < limitPrice)
                        continue;
                }
                else
                {
                    if (offerPremium > limitPrice)
                        continue;
                }
            }

            std::uint32_t const availableQuantity = sleItem->getFieldU32(sfOpenInterest);
            std::uint32_t const quantityToSeal =
                std::min(availableQuantity, desiredQuantity - totalSealedQuantity);

            sleItem->setFieldU32(sfOpenInterest, availableQuantity - quantityToSeal);

            AccountID const accountID = sleItem->getAccountID(sfOwner);

            sealedOptions.push_back({offerIndex, accountID, quantityToSeal, offerPremium});

            STArray sealedOptionsArray = sleItem->isFieldPresent(sfSealedOptions)
                ? sleItem->getFieldArray(sfSealedOptions)
                : STArray();
            sealedOptionsArray.push_back(makeSealedOption(account, optionIndex, quantityToSeal));
            sleItem->setFieldArray(sfSealedOptions, std::move(sealedOptionsArray));

            view.update(sleItem);

            totalSealedQuantity += quantityToSeal;

            if (totalSealedQuantity >= desiredQuantity)
                return sealedOptions;

        } while (cdirNext(view, offerDir->key(), offerDir, bookEntry, offerIndex));

        key = view.succ(offerDir->key(), bookEnd);
    }

    return sealedOptions;
}

TER
createOffer(
    ApplyView& view,
    AccountID const& account,
    Keylet const& optionOfferKeylet,
    std::uint32_t flags,
    std::uint32_t quantity,
    std::uint32_t openInterest,
    STAmount const& premium,
    bool isSell,
    STAmount const& lockedAmount,
    Issue const& issue,
    STAmount const& strikePrice,
    std::int64_t strike,
    std::uint32_t expiration,
    Keylet const& optionBookDirKeylet,
    std::vector<SealedOptionData> const& sealedOptions,
    beast::Journal j)
{
    JLOG(j.trace()) << "OptionHelpers::createOffer: account=" << to_string(account)
                    << ", strikePrice=" << strikePrice << ", expiration=" << expiration
                    << ", quantity=" << quantity << ", openInterest=" << openInterest
                    << ", premium=" << premium << ", isSell=" << isSell
                    << ", lockedAmount=" << lockedAmount;

    auto sleSrcAcc = view.peek(keylet::account(account));
    if (!sleSrcAcc)
        return terNO_ACCOUNT;

    // The account needs the reserve for one more owned object.
    XRPAmount const reserve =
        view.fees().accountReserve(sleSrcAcc->getFieldU32(sfOwnerCount) + 1, 1);
    XRPAmount const sourceBalance = sleSrcAcc->getFieldAmount(sfBalance).xrp();
    if (sourceBalance < reserve)
        return tecINSUFFICIENT_RESERVE;

    increaseOwnerCount(view, sleSrcAcc, SLE::pointer(), 1, j);

    auto optionOffer = std::make_shared<SLE>(optionOfferKeylet);

    auto const page =
        view.dirInsert(keylet::ownerDir(account), optionOfferKeylet, describeOwnerDir(account));
    if (!page)
    {
        JLOG(j.trace()) << "OptionHelpers::createOffer: failed to add offer to owner dir";
        return tecDIR_FULL;
    }

    optionOffer->setFlag(flags);
    optionOffer->setAccountID(sfOwner, account);
    optionOffer->setFieldU64(sfOwnerNode, *page);
    optionOffer->setFieldAmount(sfStrikePrice, strikePrice);
    optionOffer->setFieldIssue(sfAsset, STIssue{sfAsset, issue});
    optionOffer->setFieldU32(sfExpiration, expiration);
    optionOffer->setFieldU32(sfQuantity, quantity);
    optionOffer->setFieldU32(sfOpenInterest, openInterest);
    optionOffer->setFieldAmount(sfPremium, premium);
    optionOffer->setFieldAmount(sfAmount, STAmount(0));

    STArray sealedOptionsArray;
    for (auto const& sealedOption : sealedOptions)
    {
        sealedOptionsArray.push_back(makeSealedOption(
            sealedOption.account, sealedOption.offerID, sealedOption.quantitySealed));
    }
    optionOffer->setFieldArray(sfSealedOptions, std::move(sealedOptionsArray));

    // A sell offer records the collateral it locked.
    if (isSell)
        optionOffer->setFieldAmount(sfAmount, lockedAmount);

    // The quality of the book page is the premium mantissa.
    auto const dir = keylet::quality(optionBookDirKeylet, premium.mantissa());

    auto const bookNode = view.dirAppend(dir, optionOfferKeylet, [&](SLE::Ref sle) {
        sle->setFieldH160(sfTakerPaysIssuer, issue.account);
        sle->setFieldH160(sfTakerPaysCurrency, issue.currency);
        sle->setFieldU64(sfStrike, strike);
        sle->setFieldU32(sfExpiration, expiration);
        sle->setFieldU64(sfExchangeRate, premium.mantissa());
    });

    if (!bookNode)
    {
        JLOG(j.trace()) << "OptionHelpers::createOffer: failed to add offer to book";
        return tecDIR_FULL;
    }

    optionOffer->setFieldH256(sfBookDirectory, dir.key);
    optionOffer->setFieldU64(sfBookNode, *bookNode);

    view.insert(optionOffer);
    return tesSUCCESS;
}

TER
lockTokens(
    ApplyView& view,
    AccountID const& pseudoAccount,
    XRPAmount const& sourceBalance,
    AccountID const& account,
    STAmount const& amount,
    beast::Journal j)
{
    auto sleSrcAcc = view.peek(keylet::account(account));
    if (!sleSrcAcc)
        return terNO_ACCOUNT;

    if (isXRP(amount))
    {
        JLOG(j.trace()) << "OptionHelpers: XRP lock: " << pseudoAccount << ": " << amount;

        if (sourceBalance < amount.xrp())
            return tecUNFUNDED_PAYMENT;

        STAmount bal = sourceBalance;
        bal -= amount.xrp();

        if (bal < beast::kZero || bal > sourceBalance)
            return tecINTERNAL;  // LCOV_EXCL_LINE

        sleSrcAcc->setFieldAmount(sfBalance, bal);
        view.update(sleSrcAcc);
    }
    else
    {
        JLOG(j.trace()) << "OptionHelpers: IOU lock: " << pseudoAccount << ": " << amount;

        STAmount const spendableAmount =
            accountHolds(view, account, amount.get<Issue>(), FreezeHandling::ZeroIfFrozen, j);

        if (spendableAmount < amount)
            return tecINSUFFICIENT_FUNDS;

        if (auto const ter = accountSend(view, account, pseudoAccount, amount, j);
            !isTesSuccess(ter))
        {
            JLOG(j.trace()) << "OptionHelpers: accountSend failed: " << ter;
            return ter;  // LCOV_EXCL_LINE
        }
    }

    return tesSUCCESS;
}

TER
unlockTokens(
    ApplyView& view,
    AccountID const& pseudoAccount,
    AccountID const& receiver,
    SLE::Ref sleReceiver,
    STAmount const& amount,
    beast::Journal j)
{
    if (isXRP(amount))
    {
        JLOG(j.trace()) << "OptionHelpers: XRP unlock: " << amount;

        STAmount const balance = sleReceiver->getFieldAmount(sfBalance);
        STAmount bal = balance;
        bal += amount.xrp();

        if (bal < beast::kZero || bal < balance)
            return tecINTERNAL;  // LCOV_EXCL_LINE

        sleReceiver->setFieldAmount(sfBalance, bal);
        view.update(sleReceiver);
    }
    else
    {
        JLOG(j.trace()) << "OptionHelpers: IOU unlock: " << amount;

        if (auto const ter = accountSend(view, pseudoAccount, receiver, amount, j);
            !isTesSuccess(ter))
        {
            JLOG(j.trace()) << "OptionHelpers: accountSend failed: " << ter;
            return ter;  // LCOV_EXCL_LINE
        }
    }

    return tesSUCCESS;
}

TER
transferTokens(
    ApplyView& view,
    AccountID const& sender,
    AccountID const& receiver,
    STAmount const& amount,
    beast::Journal j)
{
    if (isXRP(amount))
    {
        JLOG(j.trace()) << "OptionHelpers: XRP transfer: " << amount;

        auto const sleSender = view.read(keylet::account(sender));
        if (!sleSender)
            return terNO_ACCOUNT;

        if (sleSender->getFieldAmount(sfBalance) < amount.xrp())
            return tecUNFUNDED_PAYMENT;
    }
    else
    {
        JLOG(j.trace()) << "OptionHelpers: IOU transfer: " << amount;

        STAmount const spendableAmount =
            accountHolds(view, sender, amount.get<Issue>(), FreezeHandling::ZeroIfFrozen, j);

        if (spendableAmount < amount)
        {
            JLOG(j.trace()) << "OptionHelpers: insufficient funds " << spendableAmount << " < "
                            << amount;
            return tecINSUFFICIENT_FUNDS;
        }
    }

    return accountSend(view, sender, receiver, amount, j);
}

TER
closeOffer(
    ApplyView& view,
    AccountID const& pseudoAccount,
    AccountID const& account,
    Keylet const& offerKeylet,
    bool isPut,
    bool isSell,
    Issue const& issue,
    std::uint64_t strike,
    std::uint32_t expiration,
    beast::Journal j)
{
    auto sleOffer = view.peek(offerKeylet);
    if (!sleOffer)
    {
        JLOG(j.trace()) << "OptionHelpers: option offer does not exist.";
        return tecNO_ENTRY;
    }

    if (sleOffer->getAccountID(sfOwner) != account)
    {
        JLOG(j.trace()) << "OptionHelpers: not owner of option.";
        return tecNO_PERMISSION;
    }

    // Release the collateral of a sell offer.
    if (isSell)
    {
        STAmount const lockedAmount = sleOffer->getFieldAmount(sfAmount);
        if (lockedAmount.mantissa() > 0)
        {
            auto sleSeller = view.peek(keylet::account(account));
            if (!sleSeller)
                return terNO_ACCOUNT;  // LCOV_EXCL_LINE

            if (auto const ter =
                    unlockTokens(view, pseudoAccount, account, sleSeller, lockedAmount, j);
                !isTesSuccess(ter))
                return ter;

            view.update(sleSeller);
            JLOG(j.trace()) << "OptionHelpers: unlocked " << lockedAmount << " for sell "
                            << (isPut ? "put" : "call") << " option.";
        }
    }

    // An offer with no counterparty is only deleted.
    if (!sleOffer->isFieldPresent(sfSealedOptions) ||
        sleOffer->getFieldArray(sfSealedOptions).empty())
        return deleteOffer(view, sleOffer, j);

    struct CounterpartyInfo
    {
        SLE::pointer option;
        std::uint32_t totalQuantity = 0;
        std::vector<std::size_t> sealedIndices;
    };

    std::map<UInt256, CounterpartyInfo> counterpartyMap;
    STArray const sealedOptionsArray = sleOffer->getFieldArray(sfSealedOptions);

    for (std::size_t i = 0; i < sealedOptionsArray.size(); ++i)
    {
        auto const& sealedOption = sealedOptionsArray[i];
        UInt256 const cOfferID = sealedOption.getFieldH256(sfOptionOfferID);
        std::uint32_t const sealedQuantity = sealedOption.getFieldU32(sfQuantity);

        auto cOption = view.peek(keylet::unchecked(cOfferID));
        if (!cOption)
        {
            JLOG(j.trace()) << "OptionHelpers: counterparty option not found: "
                            << to_string(cOfferID);
            return tecNO_ENTRY;
        }

        auto const it = counterpartyMap.find(cOfferID);
        if (it == counterpartyMap.end())
        {
            counterpartyMap[cOfferID] = {cOption, sealedQuantity, {i}};
        }
        else
        {
            it->second.totalQuantity += sealedQuantity;
            it->second.sealedIndices.push_back(i);
        }
    }

    STAmount const limitPrice = sleOffer->getFieldAmount(sfPremium);

    for (auto& [cOfferID, cInfo] : counterpartyMap)
    {
        auto const cOption = cInfo.option;
        std::uint32_t const totalQuantity = cInfo.totalQuantity;
        AccountID const counterpartyAccount = cOption->getAccountID(sfOwner);

        // Market orders only for now.
        bool const isMarketOrder = true;
        std::vector<SealedOptionData> newMatches;

        UInt256 const bookBase =
            getOptionBookBase(issue.account, issue.currency, strike, expiration);
        UInt256 const bookEnd = getQualityNext(bookBase);
        auto key = view.succ(bookBase, bookEnd);

        std::uint32_t totalMatchedQuantity = 0;

        while (key && totalMatchedQuantity < totalQuantity)
        {
            SLE::const_pointer offerDir = view.read(keylet::page(*key));
            if (!offerDir)
                break;

            UInt256 offerIndex;
            unsigned int bookEntry = 0;

            if (!cdirFirst(view, offerDir->key(), offerDir, bookEntry, offerIndex))
            {
                key = view.succ(offerDir->key(), bookEnd);
                continue;
            }

            do
            {
                // Exclude the counterparty offer itself.
                if (offerIndex == cOfferID)
                    continue;

                auto sleItem = view.peek(keylet::child(offerIndex));
                if (!sleItem)
                    continue;

                if (sleItem->getFieldU32(sfOpenInterest) == 0)
                    continue;

                auto const flags = sleItem->getFlags();

                bool const offerPut = (flags & tfPut) != 0u;
                if (isPut && !offerPut)
                    continue;

                bool const offerSell = (flags & tfSell) != 0u;
                if (isSell && !offerSell)
                    continue;

                STAmount const offerPremium = sleItem->getFieldAmount(sfPremium);

                if (!isMarketOrder)
                {
                    if (isSell)
                    {
                        if (offerPremium < limitPrice)
                            continue;
                    }
                    else
                    {
                        if (offerPremium > limitPrice)
                            continue;
                    }
                }

                std::uint32_t const availableQuantity = sleItem->getFieldU32(sfOpenInterest);
                std::uint32_t const quantityToSeal =
                    std::min(availableQuantity, totalQuantity - totalMatchedQuantity);

                sleItem->setFieldU32(sfOpenInterest, availableQuantity - quantityToSeal);

                AccountID const accountID = sleItem->getAccountID(sfOwner);
                newMatches.push_back({offerIndex, accountID, quantityToSeal, offerPremium});

                STArray itemSealed = sleItem->isFieldPresent(sfSealedOptions)
                    ? sleItem->getFieldArray(sfSealedOptions)
                    : STArray();
                itemSealed.push_back(
                    makeSealedOption(counterpartyAccount, cOfferID, quantityToSeal));
                sleItem->setFieldArray(sfSealedOptions, std::move(itemSealed));

                view.update(sleItem);

                totalMatchedQuantity += quantityToSeal;

                if (totalMatchedQuantity >= totalQuantity)
                    break;

            } while (cdirNext(view, offerDir->key(), offerDir, bookEntry, offerIndex));

            key = view.succ(offerDir->key(), bookEnd);
        }

        if (totalMatchedQuantity < totalQuantity)
        {
            JLOG(j.trace()) << "OptionHelpers: cannot close option, not enough matching offers "
                               "for counterparty "
                            << to_string(cOfferID) << ". Required: " << totalQuantity
                            << ", Found: " << totalMatchedQuantity;

            // Undo the matches made for this counterparty.
            for (auto const& match : newMatches)
            {
                auto matchOffer = view.peek(keylet::unchecked(match.offerID));
                if (!matchOffer)
                    continue;

                matchOffer->setFieldU32(
                    sfOpenInterest, matchOffer->getFieldU32(sfOpenInterest) + match.quantitySealed);

                if (matchOffer->isFieldPresent(sfSealedOptions))
                {
                    matchOffer->setFieldArray(
                        sfSealedOptions,
                        withoutSealedOption(matchOffer->getFieldArray(sfSealedOptions), cOfferID));
                }

                view.update(matchOffer);
            }
            return tecFAILED_PROCESSING;
        }

        // A buyer that closes receives the premium of the replacement offers.
        if (!isSell)
        {
            for (auto const& match : newMatches)
            {
                STAmount const paymentAmount = mulRound(
                    match.premium,
                    STAmount(match.premium.asset(), match.quantitySealed),
                    match.premium.asset(),
                    false);

                if (auto const ter = transferTokens(view, match.account, account, paymentAmount, j);
                    !isTesSuccess(ter))
                    return ter;
            }
        }

        // Point the counterparty at the replacement offers.
        if (cOption->isFieldPresent(sfSealedOptions))
        {
            STArray updatedSealedOptions =
                withoutSealedOption(cOption->getFieldArray(sfSealedOptions), offerKeylet.key);

            for (auto const& newMatch : newMatches)
            {
                updatedSealedOptions.push_back(
                    makeSealedOption(newMatch.account, newMatch.offerID, newMatch.quantitySealed));
            }

            cOption->setFieldArray(sfSealedOptions, updatedSealedOptions);
            view.update(cOption);
        }
    }

    return deleteOffer(view, sleOffer, j);
}

TER
exerciseOffer(
    ApplyView& view,
    AccountID const& pseudoAccount,
    bool isPut,
    STAmount const& strikePrice,
    AccountID const& buyer,
    SLE::Ref sleBuyer,
    Issue const& issue,
    STArray const& sealedOptions,
    beast::Journal j)
{
    for (auto const& sealedOption : sealedOptions)
    {
        AccountID const owner = sealedOption.getAccountID(sfOwner);
        UInt256 const offerID = sealedOption.getFieldH256(sfOptionOfferID);

        auto sleSealedOffer = view.peek(keylet::optionOffer(offerID));
        if (!sleSealedOffer)
            return tecNO_TARGET;

        std::uint32_t const quantity = sealedOption.getFieldU32(sfQuantity);
        STAmount const quantityShares = STAmount(issue, quantity);
        STAmount const totalValue = mulRound(
            strikePrice, STAmount(strikePrice.asset(), quantity), strikePrice.asset(), false);

        // A put buyer receives the strike value and delivers the asset; a
        // call buyer receives the asset and pays the strike value.
        STAmount const unlockAmount = isPut ? totalValue : quantityShares;
        STAmount const transferAmount = isPut ? quantityShares : totalValue;

        if (auto const ter = unlockTokens(view, pseudoAccount, buyer, sleBuyer, unlockAmount, j);
            !isTesSuccess(ter))
            return ter;

        if (auto const ter = transferTokens(view, buyer, owner, transferAmount, j);
            !isTesSuccess(ter))
            return ter;

        if (quantity != sleSealedOffer->getFieldU32(sfQuantity))
        {
            sleSealedOffer->setFieldAmount(
                sfAmount, sleSealedOffer->getFieldAmount(sfAmount) - unlockAmount);
            view.update(sleSealedOffer);
        }
        else
        {
            if (auto const ter = deleteOffer(view, sleSealedOffer, j); !isTesSuccess(ter))
                return ter;
        }
    }
    return tesSUCCESS;
}

TER
expireOffer(ApplyView& view, SLE::Ref sle, beast::Journal j)
{
    AccountID const account = (*sle)[sfOwner];

    auto const sleAccount = view.peek(keylet::account(account));
    if (!sleAccount)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    Asset const asset = sle->at(sfAsset);
    Issue const issue = asset.get<Issue>();
    Issue const issue2 = sle->getFieldAmount(sfStrikePrice).get<Issue>();
    auto const slePair = view.read(keylet::optionPair(issue, issue2));
    if (!slePair)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    AccountID const pseudoAccount = slePair->getAccountID(sfAccount);
    bool const isSell = (sle->getFlags() & tfSell) != 0u;
    UInt256 const offerID = sle->key();

    // Return the collateral of a sell offer.
    if (isSell)
    {
        STAmount const lockedAmount = sle->getFieldAmount(sfAmount);
        if (lockedAmount.mantissa() > 0)
        {
            if (auto const ter =
                    unlockTokens(view, pseudoAccount, account, sleAccount, lockedAmount, j);
                !isTesSuccess(ter))
                return ter;

            view.update(sleAccount);
        }
    }

    // Remove the references to this offer from its counterparties.
    if (sle->isFieldPresent(sfSealedOptions) && !sle->getFieldArray(sfSealedOptions).empty())
    {
        STArray const sealedOptions = sle->getFieldArray(sfSealedOptions);
        for (auto const& sealedOption : sealedOptions)
        {
            UInt256 const cOfferID = sealedOption.getFieldH256(sfOptionOfferID);
            auto cOption = view.peek(keylet::unchecked(cOfferID));
            if (cOption && cOption->isFieldPresent(sfSealedOptions))
            {
                cOption->setFieldArray(
                    sfSealedOptions,
                    withoutSealedOption(cOption->getFieldArray(sfSealedOptions), offerID));
                view.update(cOption);
            }
        }
    }

    return deleteOffer(view, sle, j);
}

TER
deleteOffer(ApplyView& view, SLE::Ref sle, beast::Journal j)
{
    if (!sle)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    AccountID const account = (*sle)[sfOwner];

    auto const sleAccount = view.peek(keylet::account(account));
    if (!sleAccount)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    if (!view.dirRemove(keylet::ownerDir(account), (*sle)[sfOwnerNode], sle->key(), true))
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "Unable to delete OptionOffer from owner.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    if (sle->isFieldPresent(sfBookDirectory) && sle->isFieldPresent(sfBookNode))
    {
        if (!view.dirRemove(
                keylet::page(sle->getFieldH256(sfBookDirectory)),
                (*sle)[sfBookNode],
                sle->key(),
                true))
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Unable to delete OptionOffer from book.";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
    }

    decreaseOwnerCount(view, sleAccount, SLE::pointer(), 1, j);

    view.erase(sle);

    return tesSUCCESS;
}

}  // namespace xrpl::option
