#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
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
// Trust line operations
//
//------------------------------------------------------------------------------

/**
 * Create a trust line
 *
 * This can set an initial balance.
 *
 * @param view The apply view to create the trust line in
 * @param bSrcHigh True if the source account is the high account of the line
 * @param uSrcAccountID The source account
 * @param uDstAccountID The destination account
 * @param uIndex The key of the new RippleState entry
 * @param account The entry of the account being set. Its owner count increases by one. It must
 * be over view.
 * @param bAuth True to authorize the account
 * @param bNoRipple True if others cannot ripple through the line
 * @param bFreeze True if funds cannot leave
 * @param bDeepFreeze True if the account can neither receive nor send funds
 * @param saBalance The balance of the account being set. The issuer should be noAccount().
 * @param saLimit The limit for the account being set. The issuer should be the account being set.
 * @param uQualityIn The incoming quality, 0 for the default
 * @param uQualityOut The outgoing quality, 0 for the default
 * @param sponsor The entry of the reserve sponsor, or nullptr if the line is not sponsored
 * @param j Journal for logging
 * @return tesSUCCESS on success, tecDIR_FULL if an owner directory is full, tecNO_TARGET if the
 * other account of the line does not exist
 */
[[nodiscard]] TER
trustCreate(
    ApplyView& view,
    bool const bSrcHigh,
    AccountID const& uSrcAccountID,
    AccountID const& uDstAccountID,
    UInt256 const& uIndex,       // --> ripple state entry
    AccountRootEntryW& account,  // --> the account being set.
    bool const bAuth,            // --> authorize account.
    bool const bNoRipple,        // --> others cannot ripple through
    bool const bFreeze,          // --> funds cannot leave
    bool bDeepFreeze,            // --> can neither receive nor send funds
    STAmount const& saBalance,   // --> balance of account being set.
                                 // Issuer should be noAccount()
    STAmount const& saLimit,     // --> limit for account being set.
                                 // Issuer should be the account being set.
    std::uint32_t uQualityIn,
    std::uint32_t uQualityOut,
    AccountRootEntryW* sponsor,
    beast::Journal j);

/**
 * Options for trustDelete().
 */
struct TrustDeleteOptions
{
    EraseMode eraseMode = EraseMode::Normal;
};

[[nodiscard]] TER
trustDelete(
    ApplyView& view,
    SLE::Ref sleRippleState,
    AccountID const& uLowAccountID,
    AccountID const& uHighAccountID,
    beast::Journal j,
    TrustDeleteOptions options = {});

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
    AccountRootEntryW* sponsor,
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
 * Delete trustline to AMM. The passed `sle` must be obtained from a prior
 * call to view.peek(). Fail if neither side of the trustline is AMM or
 * if ammAccountID is seated and is not one of the trustline's side.
 */
[[nodiscard]] TER
deleteAMMTrustLine(
    ApplyView& view,
    SLE::Pointer sleState,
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
