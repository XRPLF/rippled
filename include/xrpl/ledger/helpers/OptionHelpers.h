#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <vector>

namespace xrpl::option {

/**
 * Data for a sealed (matched) option agreement between two parties.
 */
struct SealedOptionData
{
    /**
     * Key of the counterparty's OptionOffer.
     */
    UInt256 offerID;
    /**
     * Account of the counterparty.
     */
    AccountID account;
    /**
     * Quantity of the option sealed with the counterparty.
     */
    std::uint32_t quantitySealed = 0;
    /**
     * Premium of the counterparty's offer.
     */
    STAmount premium;
};

/**
 * Match option offers in the option book of one series.
 *
 * For each match, reduce the open interest of the matched offer and add a
 * sealed option that names the requester to it.
 *
 * @param view The view to change.
 * @param issue The underlying asset.
 * @param strike The strike price as an integer.
 * @param expiration The expiration of the series.
 * @param isPut True for a put, false for a call.
 * @param isSell True for a sell offer, false for a buy offer.
 * @param desiredQuantity The quantity to match.
 * @param account The account of the requester.
 * @param optionIndex The key of the requester's OptionOffer.
 * @param isMarketOrder True to ignore the limit price.
 * @param limitPrice The limit price of a limit order.
 * @return The matched offers.
 */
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
    STAmount const& limitPrice);

/**
 * Create an OptionOffer and add it to its owner directory and option book.
 *
 * @param view The view to change.
 * @param account The owner of the offer.
 * @param optionOfferKeylet The keylet of the new offer.
 * @param flags The transaction flags, stored on the offer.
 * @param quantity The total quantity of the offer.
 * @param openInterest The quantity not yet matched.
 * @param premium The premium of the offer.
 * @param isSell True for a sell offer.
 * @param lockedAmount The collateral locked for a sell offer.
 * @param issue The underlying asset.
 * @param strikePrice The strike price.
 * @param strike The strike price as an integer.
 * @param expiration The expiration of the series.
 * @param optionBookDirKeylet The first page of the option book.
 * @param sealedOptions The matched counterparties.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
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
    beast::Journal j);

/**
 * Lock collateral for a sell offer.
 *
 * XRP is removed from the account balance and held by the offer's sfAmount.
 * A token is sent to the OptionPair pseudo-account.
 *
 * @param view The view to change.
 * @param pseudoAccount The OptionPair pseudo-account.
 * @param sourceBalance The XRP balance of the account after the fee.
 * @param account The account that locks the collateral.
 * @param amount The amount to lock.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
TER
lockTokens(
    ApplyView& view,
    AccountID const& pseudoAccount,
    XRPAmount const& sourceBalance,
    AccountID const& account,
    STAmount const& amount,
    beast::Journal j);

/**
 * Release collateral that lockTokens locked.
 *
 * @param view The view to change.
 * @param pseudoAccount The OptionPair pseudo-account.
 * @param receiver The account that receives the collateral.
 * @param sleReceiver The AccountRoot of the receiver.
 * @param amount The amount to release.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
TER
unlockTokens(
    ApplyView& view,
    AccountID const& pseudoAccount,
    AccountID const& receiver,
    SLE::Ref sleReceiver,
    STAmount const& amount,
    beast::Journal j);

/**
 * Send XRP or a token from one account to another.
 *
 * @param view The view to change.
 * @param sender The account that sends.
 * @param receiver The account that receives.
 * @param amount The amount to send.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
TER
transferTokens(
    ApplyView& view,
    AccountID const& sender,
    AccountID const& receiver,
    STAmount const& amount,
    beast::Journal j);

/**
 * Close an OptionOffer, and move each sealed counterparty to a replacement
 * offer from the book.
 *
 * @param view The view to change.
 * @param pseudoAccount The OptionPair pseudo-account.
 * @param account The owner of the offer.
 * @param offerKeylet The keylet of the offer.
 * @param isPut True for a put.
 * @param isSell True for a sell offer.
 * @param issue The underlying asset.
 * @param strike The strike price as an integer.
 * @param expiration The expiration of the series.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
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
    beast::Journal j);

/**
 * Exercise the sealed options of a buy offer.
 *
 * @param view The view to change.
 * @param pseudoAccount The OptionPair pseudo-account.
 * @param isPut True for a put.
 * @param strikePrice The strike price.
 * @param buyer The account that exercises.
 * @param sleBuyer The AccountRoot of the buyer.
 * @param issue The underlying asset.
 * @param sealedOptions The sealed options to exercise.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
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
    beast::Journal j);

/**
 * Expire an OptionOffer: release its collateral, remove references to it
 * from counterparties, and delete it.
 *
 * @param view The view to change.
 * @param sle The OptionOffer.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
TER
expireOffer(ApplyView& view, SLE::Ref sle, beast::Journal j);

/**
 * Remove an OptionOffer from its directories and delete it.
 *
 * @param view The view to change.
 * @param sle The OptionOffer.
 * @param j The journal for log output.
 * @return tesSUCCESS, or the failure code.
 */
TER
deleteOffer(ApplyView& view, SLE::Ref sle, beast::Journal j);

}  // namespace xrpl::option
