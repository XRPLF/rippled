#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/RippleStateEntry.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/IOUAmount.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <optional>

//------------------------------------------------------------------------------
//
// RippleState (Trustline) helpers
//
//------------------------------------------------------------------------------

namespace xrpl {

//------------------------------------------------------------------------------
//
// Credit functions (from Credit.h)
//
//------------------------------------------------------------------------------

/**
 * Calculate the maximum amount of IOUs that an account can hold
 * @param view the ledger to check against.
 * @param account the account of interest.
 * @param issuer the issuer of the IOU.
 * @param currency the IOU to check.
 * @return The maximum amount that can be held.
 */
/** @{ */
STAmount
creditLimit(
    ReadView const& view,
    AccountID const& account,
    AccountID const& issuer,
    Currency const& currency);

IOUAmount
creditLimit2(ReadView const& v, AccountID const& acc, AccountID const& iss, Currency const& cur);
/** @} */

/**
 * Returns the amount of IOUs issued by issuer that are held by an account
 * @param view the ledger to check against.
 * @param account the account of interest.
 * @param issuer the issuer of the IOU.
 * @param currency the IOU to check.
 */
/** @{ */
STAmount
creditBalance(
    ReadView const& view,
    AccountID const& account,
    AccountID const& issuer,
    Currency const& currency);
/** @} */

//------------------------------------------------------------------------------
//
// Freeze checking (IOU-specific)
//
//------------------------------------------------------------------------------

[[nodiscard]] bool
isIndividualFrozen(
    ReadView const& view,
    AccountID const& account,
    Currency const& currency,
    AccountID const& issuer);

[[nodiscard]] inline bool
isIndividualFrozen(ReadView const& view, AccountID const& account, Issue const& issue)
{
    return isIndividualFrozen(view, account, issue.currency, issue.account);
}

[[nodiscard]] bool
isFrozen(
    ReadView const& view,
    AccountID const& account,
    Currency const& currency,
    AccountID const& issuer);

[[nodiscard]] inline bool
isFrozen(ReadView const& view, AccountID const& account, Issue const& issue)
{
    return isFrozen(view, account, issue.currency, issue.account);
}

// Overload with depth parameter for uniformity with MPTIssue version.
// The depth parameter is ignored for IOUs since they don't have vault recursion.
[[nodiscard]] inline bool
isFrozen(ReadView const& view, AccountID const& account, Issue const& issue, std::uint8_t /*depth*/)
{
    return isFrozen(view, account, issue);
}

[[nodiscard]] bool
isDeepFrozen(
    ReadView const& view,
    AccountID const& account,
    Currency const& currency,
    AccountID const& issuer);

[[nodiscard]] inline bool
isDeepFrozen(
    ReadView const& view,
    AccountID const& account,
    Issue const& issue,
    std::uint8_t = 0 /*ignored*/)
{
    return isDeepFrozen(view, account, issue.currency, issue.account);
}

[[nodiscard]] inline TER
checkDeepFrozen(ReadView const& view, AccountID const& account, Issue const& issue)
{
    return isDeepFrozen(view, account, issue) ? (TER)tecFROZEN : (TER)tesSUCCESS;
}

//------------------------------------------------------------------------------
//
// IOU issuance/redemption
//
//------------------------------------------------------------------------------

[[nodiscard]] TER
issueIOU(
    ApplyView& view,
    AccountID const& account,
    STAmount const& amount,
    Issue const& issue,
    SLE::Ref sponsorSle,
    beast::Journal j);

[[nodiscard]] TER
redeemIOU(
    ApplyView& view,
    AccountID const& account,
    STAmount const& amount,
    Issue const& issue,
    beast::Journal j);

//------------------------------------------------------------------------------
//
// Authorization and transfer checks (IOU-specific)
//
//------------------------------------------------------------------------------

/**
 * Check if the account lacks required authorization.
 *
 * Return tecNO_AUTH or tecNO_LINE if it does
 * and tesSUCCESS otherwise.
 *
 * If StrongAuth then return tecNO_LINE if the RippleState doesn't exist. Return
 * tecNO_AUTH if lsfRequireAuth is set on the issuer's AccountRoot, and the
 * RippleState does exist, and the RippleState is not authorized.
 *
 * If WeakAuth then return tecNO_AUTH if lsfRequireAuth is set, and the
 * RippleState exists, and is not authorized. Return tecNO_LINE if
 * lsfRequireAuth is set and the RippleState doesn't exist. Consequently, if
 * WeakAuth and lsfRequireAuth is *not* set, this function will return
 * tesSUCCESS even if RippleState does *not* exist.
 *
 * The default "Legacy" auth type is equivalent to WeakAuth.
 */
[[nodiscard]] TER
requireAuth(
    ReadView const& view,
    Issue const& issue,
    AccountID const& account,
    AuthType authType = AuthType::Legacy);

/**
 * Check if the destination account is allowed
 *  to receive IOU. Return terNO_RIPPLE if rippling is
 *  disabled on both sides and tesSUCCESS otherwise.
 */
[[nodiscard]] TER
canTransfer(ReadView const& view, Issue const& issue, AccountID const& from, AccountID const& to);

//------------------------------------------------------------------------------
//
// Empty holding operations (IOU-specific)
//
//------------------------------------------------------------------------------

/**
 * XRP and the issuer itself are always tesSUCCESS. Otherwise, after
 * fixCleanup3_4_0, an existing trust line returns tecDUPLICATE without
 * consulting issuer freeze or DefaultRipple; both still apply on the create
 * path (DefaultRipple off is terNO_RIPPLE). canAddHolding() ignores existing
 * holdings, so transactors that may create a holding in doApply should gate
 * their preclaim call on it: after the amendment only when no holding
 * exists, before it always.
 */
[[nodiscard]] TER
addEmptyHolding(
    ApplyViewContext ctx,
    AccountID const& accountID,
    XRPAmount priorBalance,
    Issue const& issue,
    beast::Journal journal);

/**
 * Removes an empty holding of an XRP or IOU asset.
 *
 * For XRP, this only checks that the account balance is zero. For an IOU, this
 * removes the trust line if @p accountID holds no balance on it; if @p accountID
 * is the issuer, the line is removed whatever its balance.
 *
 * @param ctx The context of the applying transaction.
 * @param accountID The account that holds the asset.
 * @param issue The asset.
 * @param journal The journal to log to.
 * @return tesSUCCESS if the holding is removed, or for XRP with a zero
 *         balance. tecHAS_OBLIGATIONS if the account holds a non-zero
 *         balance. tecOBJECT_NOT_FOUND if @p accountID is not the issuer and
 *         has no trust line. tecINTERNAL if the account does not exist. For
 *         an IOU, any error of RippleStateEntry::removeIfEmpty().
 */
[[nodiscard]] TER
removeEmptyHolding(
    ApplyViewContext ctx,
    AccountID const& accountID,
    Issue const& issue,
    beast::Journal journal);

/**
 * Options for deleteAMMTrustLine().
 */
struct DeleteAMMTrustLineOptions
{
    EraseMode eraseMode = EraseMode::Normal;
};

/**
 * Delete a trust line to an AMM.
 *
 * @param view The view to apply the deletion to.
 * @param sleState The trust line to delete. It must exist and must have been
 *        peeked from @p view.
 * @param ammAccountID If set, the AMM account that must be one side of the
 *        trust line.
 * @param j The journal to log to.
 * @param options Options for the deletion.
 * @return tesSUCCESS if the trust line is deleted. terNO_AMM if neither side
 *         of the trust line is an AMM account, or if @p ammAccountID is set
 *         and is not a side of the trust line. tecINTERNAL if @p sleState is
 *         not a trust line, if an account on either side does not exist, if
 *         both sides are AMM accounts, or if the AMM side has no reserve
 *         flag. The error from the removal if it fails.
 */
[[nodiscard]] TER
deleteAMMTrustLine(
    ApplyView& view,
    RippleStateEntryW& sleState,
    std::optional<AccountID> const& ammAccountID,
    beast::Journal j,
    DeleteAMMTrustLineOptions options = {});

/**
 * Delete AMMs MPToken. The passed `sle` must be obtained from a prior
 * call to view.peek().
 */
[[nodiscard]] TER
deleteAMMMPToken(
    ApplyView& view,
    SLE::Pointer sleMPT,
    AccountID const& ammAccountID,
    beast::Journal j);

}  // namespace xrpl
