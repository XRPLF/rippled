#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/NFTokenPageEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace xrpl::nft {

/**
 * Delete up to a specified number of offers from the specified token offer
 * directory.
 */
std::size_t
removeTokenOffersWithLimit(
    ApplyView& view,
    Keylet const& directory,
    std::size_t maxDeletableOffers);

/**
 * Finds the specified token in the owner's token directory.
 *
 * @param view the ledger view to read from.
 * @param owner the account that owns the token.
 * @param nftokenID the ID of the token to look for.
 * @return the token, or std::nullopt if @p owner does not hold it.
 */
std::optional<STObject>
findToken(ReadView const& view, AccountID const& owner, UInt256 const& nftokenID);

/**
 * A token and the page of the owner's token directory that holds it.
 */
struct TokenAndPage
{
    STObject token;
    NFTokenPageEntryW page;

    /**
     * @param token the token.
     * @param page the page that holds @p token.
     */
    TokenAndPage(STObject token, NFTokenPageEntryW page)
        : token(std::move(token)), page(std::move(page))
    {
    }
};

/**
 * Finds the token in the owner's token directory, together with its page.
 *
 * @param view the ledger view to peek from.
 * @param owner the account that owns the token.
 * @param nftokenID the ID of the token to look for.
 * @return the token and its page, or std::nullopt if @p owner does not hold
 *         the token.
 */
std::optional<TokenAndPage>
findTokenAndPage(ApplyView& view, AccountID const& owner, UInt256 const& nftokenID);

/**
 * Inserts the token into the owner's token directory. Creates or splits pages
 * as needed.
 *
 * @param view the ledger view to modify.
 * @param owner the account that owns the token.
 * @param nft the token to insert. It must have an sfNFTokenID.
 * @return tesSUCCESS, or tecNO_SUITABLE_NFTOKEN_PAGE if @p owner cannot store
 *         the token because no page has room for it.
 */
TER
insertToken(ApplyView& view, AccountID owner, STObject&& nft);

/**
 * Removes the token from the owner's token directory. Merges or erases pages
 * as needed.
 *
 * @param view the ledger view to modify.
 * @param owner the account that owns the token.
 * @param nftokenID the ID of the token to remove.
 * @return tesSUCCESS, or tecNO_ENTRY if @p owner does not hold the token.
 * @throws std::runtime_error if a link between pages is broken.
 */
TER
removeToken(ApplyView& view, AccountID const& owner, UInt256 const& nftokenID);

/**
 * Removes the token from the given page of the owner's token directory.
 *
 * @param view the ledger view to modify.
 * @param owner the account that owns the token.
 * @param nftokenID the ID of the token to remove.
 * @param page the page that is expected to hold the token.
 * @return tesSUCCESS, or tecNO_ENTRY if @p page does not hold the token.
 * @throws std::runtime_error if a link between pages is broken.
 */
TER
removeToken(
    ApplyView& view,
    AccountID const& owner,
    UInt256 const& nftokenID,
    NFTokenPageEntryW& page);

/**
 * Options for deleteTokenOffer().
 */
struct DeleteTokenOfferOptions
{
    EraseMode eraseMode = EraseMode::Normal;
};

/**
 * Deletes the given token offer.
 *
 * An offer is tracked in two separate places:
 *     - The token's 'buy' directory, if it's a buy offer; or
 *     - The token's 'sell' directory, if it's a sell offer; and
 *     - The owner directory of the account that placed the offer.
 *
 * The offer also consumes one incremental reserve.
 *
 * @param options Options for the delete.
 */
bool
deleteTokenOffer(ApplyView& view, SLE::Ref offer, DeleteTokenOfferOptions options = {});

/**
 * Repairs the links in an NFTokenPage directory.
 *
 * Returns true if a repair took place, otherwise false.
 */
bool
repairNFTokenDirectoryLinks(ApplyView& view, AccountID const& owner);

bool
compareTokens(UInt256 const& a, UInt256 const& b);

/**
 * Sets or removes the URI of a token in the owner's token directory.
 *
 * @param view the ledger view to modify.
 * @param owner the account that owns the token.
 * @param nftokenID the ID of the token to update.
 * @param uri the new URI, or std::nullopt to remove the URI.
 * @return tesSUCCESS, or tecINTERNAL if @p owner does not hold the token. The
 *         caller must make sure that @p owner holds the token, so tecINTERNAL
 *         is not expected.
 */
TER
changeTokenURI(
    ApplyView& view,
    AccountID const& owner,
    UInt256 const& nftokenID,
    std::optional<xrpl::Slice> const& uri);

/**
 * Preflight checks shared by NFTokenCreateOffer and NFTokenMint
 */
NotTEC
tokenOfferCreatePreflight(
    AccountID const& acctID,
    STAmount const& amount,
    std::optional<AccountID> const& dest,
    std::optional<std::uint32_t> const& expiration,
    std::uint16_t nftFlags,
    Rules const& rules,
    std::optional<AccountID> const& owner = std::nullopt,
    std::uint32_t txFlags = tfSellNFToken);

/**
 * Preclaim checks shared by NFTokenCreateOffer and NFTokenMint
 */
TER
tokenOfferCreatePreclaim(
    ReadView const& view,
    AccountID const& acctID,
    AccountID const& nftIssuer,
    STAmount const& amount,
    std::optional<AccountID> const& dest,
    std::uint16_t nftFlags,
    std::uint16_t xferFee,
    beast::Journal j,
    std::optional<AccountID> const& owner = std::nullopt,
    std::uint32_t txFlags = tfSellNFToken);

/**
 * doApply implementation shared by NFTokenCreateOffer and NFTokenMint
 */
TER
tokenOfferCreateApply(
    ApplyView& view,
    AccountID const& acctID,
    STAmount const& amount,
    std::optional<AccountID> const& dest,
    std::optional<std::uint32_t> const& expiration,
    SeqProxy seqProxy,
    UInt256 const& nftokenID,
    XRPAmount const& priorBalance,
    beast::Journal j,
    std::uint32_t txFlags = tfSellNFToken);

TER
checkTrustlineAuthorized(
    ReadView const& view,
    AccountID const id,
    beast::Journal const j,
    Issue const& issue);

TER
checkTrustlineDeepFrozen(
    ReadView const& view,
    AccountID const id,
    beast::Journal const j,
    Issue const& issue);

}  // namespace xrpl::nft
