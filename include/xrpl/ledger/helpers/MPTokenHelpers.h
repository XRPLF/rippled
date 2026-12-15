#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Rate.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <cstdint>
#include <initializer_list>
#include <optional>

namespace xrpl {

//------------------------------------------------------------------------------
//
// Freeze checking (MPT-specific)
//
//------------------------------------------------------------------------------

[[nodiscard]] bool
isGlobalFrozen(ReadView const& view, MPTIssue const& mptIssue);

[[nodiscard]] bool
isGlobalFrozen(SLE const& issuanceSle);

/**
 * Returns true if @p account's MPToken for @p mptIssue carries the
 * individual-lock flag (lsfMPTLocked).
 *
 * @warning This checks only the raw per-holder lock bit.  It does **not**
 * perform the transitive vault pseudo-account check: if @p mptIssue is a
 * vault share whose underlying asset is frozen, this function returns false.
 * Call @ref isFrozen instead when determining whether an account may send or
 * receive tokens — it combines isIndividualFrozen, isGlobalFrozen, and
 * isVaultPseudoAccountFrozen into a single complete check.
 */

[[nodiscard]] bool
isIndividualFrozen(ReadView const& view, AccountID const& account, MPTIssue const& mptIssue);

/**
 * Returns true if @p account cannot send or receive tokens of @p mptIssue
 * because a freeze applies. This is the complete check callers should use
 * before moving MPT value: it combines
 * @ref isGlobalFrozen(ReadView const&, MPTIssue const&) (issuance-level lock),
 * @ref isIndividualFrozen (per-holder lock bit), and the transitive
 * vault pseudo-account check (if @p mptIssue is a vault share, the underlying
 * asset is checked, and so on recursively up to @c maxAssetCheckDepth).
 *
 * The @c SLE overload takes an already-loaded ltMPTOKEN_ISSUANCE ledger entry.
 * For an ltMPTOKEN, use MPTokenEntry::isFrozen().
 * @ref isAnyFrozen answers the same question for a set of accounts and returns true
 * if the freeze applies to any of them.
 *
 * @param depth Current recursion depth for the vault-share walk. Callers
 * outside this module should leave it at the default.
 */
[[nodiscard]] bool
isFrozen(
    ReadView const& view,
    AccountID const& account,
    MPTIssue const& mptIssue,
    std::uint8_t depth = 0);

/**
 * SLE overload: pass an already-loaded ltMPTOKEN_ISSUANCE to reuse it for the
 * freeze checks and avoid re-reading it. @p sle is used directly for
 * global-freeze and vault-pseudo-account, and the caller's holder row is read
 * for the individual-lock check.
 */
[[nodiscard]] bool
isFrozen(ReadView const& view, AccountID const& account, SLE const& sle, std::uint8_t depth = 0);

[[nodiscard]] bool
isAnyFrozen(
    ReadView const& view,
    std::initializer_list<AccountID> const& accounts,
    MPTIssue const& mptIssue,
    std::uint8_t depth = 0);

//------------------------------------------------------------------------------
//
// Transfer rate (MPT-specific)
//
//------------------------------------------------------------------------------

/**
 * Returns MPT transfer fee as Rate. Rate specifies
 * the fee as fractions of 1 billion. For example, 1% transfer rate
 * is represented as 1,010,000,000.
 * @param issuanceID MPTokenIssuanceID of MPTTokenIssuance object
 */
[[nodiscard]] Rate
transferRate(ReadView const& view, MPTID const& issuanceID);

//------------------------------------------------------------------------------
//
// Holding checks (MPT-specific)
//
//------------------------------------------------------------------------------

[[nodiscard]] TER
canAddHolding(ReadView const& view, MPTIssue const& mptIssue);

//------------------------------------------------------------------------------
//
// Authorization (MPT-specific)
//
//------------------------------------------------------------------------------

[[nodiscard]] TER
authorizeMPToken(
    ApplyViewContext ctx,
    XRPAmount const& priorBalance,
    MPTID const& mptIssuanceID,
    AccountID const& account,
    beast::Journal journal,
    std::uint32_t flags = 0,
    std::optional<AccountID> holderID = std::nullopt);

/**
 * Check if the account lacks required authorization for MPT.
 *
 * requireAuth check is recursive for MPT shares in a vault, descending to
 * assets in the vault, up to maxAssetCheckDepth recursion depth. This is
 * purely defensive, as we currently do not allow such vaults to be created.
 * WeakAuth intentionally allows missing MPTokens under MPToken V2.
 */
[[nodiscard]] TER
requireAuth(
    ReadView const& view,
    MPTIssue const& mptIssue,
    AccountID const& account,
    AuthType authType = AuthType::Legacy,
    std::uint8_t depth = 0);

/**
 * Enforce account has MPToken to match its authorization.
 *
 *   Called from doApply - it will check for expired (and delete if found any)
 *   credentials matching DomainID set in MPTokenIssuance. Must be called if
 *   requireAuth(...MPTIssue...) returned tesSUCCESS or tecEXPIRED in preclaim.
 */
[[nodiscard]] TER
enforceMPTokenAuthorization(
    ApplyViewContext ctx,
    MPTID const& mptIssuanceID,
    AccountID const& account,
    XRPAmount const& priorBalance,
    beast::Journal j);

/**
 * Resolve the underlying asset of a vault share.
 *
 * Reads sfReferenceHolding from @p sleShareIssuance to determine which
 * asset the vault wraps. @p sleHolding must be the SLE that
 * sfReferenceHolding points to — either an ltMPTOKEN (returns its
 * MPTIssue) or an ltRIPPLE_STATE (returns its low/high Issue).
 *
 * @pre Both SLEs must exist and @p sleHolding must be of type ltMPTOKEN
 *      or ltRIPPLE_STATE. Passing any other type is undefined behaviour.
 * @param sleShareIssuance  MPTokenIssuance SLE for the vault share token.
 * @param sleHolding        SLE referenced by sfReferenceHolding.
 * @return The underlying Asset (MPTIssue or Issue).
 */
[[nodiscard]] Asset
assetOfHolding(SLE const& sleShareIssuance, SLE const& sleHolding);

/**
 * Check whether @p to may receive the given MPT from @p from.
 *
 * The check passes when any of the following is true:
 * - @p waive is WaiveMPTCanTransfer::Yes (recovery-path exemption), or
 * - @p from or @p to is the issuer, or
 * - lsfMPTCanTransfer is set on the MPTokenIssuance.
 *
 * For vault shares (MPTokenIssuances that carry sfReferenceHolding) the
 * check recurses into the underlying asset's transferability. This
 * recursion is defensive; vault-of-vault-shares is rejected at vault
 * creation, so in practice depth never exceeds 1.
 *
 * @param view      Ledger state to read from.
 * @param mptIssue  The MPT issuance being transferred.
 * @param from      Sending account.
 * @param to        Receiving account.
 * @param waive     WaiveMPTCanTransfer::Yes skips the lsfMPTCanTransfer
 *                  check. Use for recovery paths (e.g. unwinding SAV or
 *                  Lending Protocol positions after an issuer revokes
 *                  transferability).
 * @param depth     Recursion depth; bounded at kMaxAssetCheckDepth.
 * @return tesSUCCESS if the transfer is allowed, tecNO_AUTH otherwise.
 */
[[nodiscard]] TER
canTransfer(
    ReadView const& view,
    MPTIssue const& mptIssue,
    AccountID const& from,
    AccountID const& to,
    WaiveMPTCanTransfer waive = WaiveMPTCanTransfer::No,
    std::uint8_t depth = 0);

/**
 * Check whether @p asset may be traded on the DEX.
 *
 * For IOU assets the check delegates to the existing offer/AMM freeze
 * logic. For MPT assets it checks lsfMPTCanTrade on the MPTokenIssuance.
 * Vault shares recurse into the underlying asset's tradability via
 * sfReferenceHolding; depth is bounded at kMaxAssetCheckDepth.
 *
 * @param view   Ledger state to read from.
 * @param asset  The asset to check.
 * @param depth  Recursion depth; bounded at kMaxAssetCheckDepth.
 * @return tesSUCCESS if trading is allowed, tecNO_PERMISSION otherwise.
 */
[[nodiscard]] TER
canTrade(ReadView const& view, Asset const& asset, std::uint8_t depth = 0);

/**
 * Convenience to combine canTrade/Transfer. Returns tesSUCCESS if Asset is Issue.
 */
[[nodiscard]] TER
canMPTTradeAndTransfer(
    ReadView const& v,
    Asset const& asset,
    AccountID const& from,
    AccountID const& to);

//------------------------------------------------------------------------------
//
// Empty holding operations (MPT-specific)
//
//------------------------------------------------------------------------------

[[nodiscard]] TER
addEmptyHolding(
    ApplyViewContext ctx,
    AccountID const& accountID,
    XRPAmount priorBalance,
    MPTIssue const& mptIssue,
    beast::Journal journal);

/**
 * Removes @p accountID's MPToken for @p mptIssue if it holds nothing. The
 * owner count is decreased and the MPToken is erased.
 *
 * @param ctx The apply view context.
 * @param accountID The holder to remove the MPToken of.
 * @param mptIssue The MPT whose holding to remove.
 * @param journal Journal for logging.
 * @return tesSUCCESS if the MPToken was removed, or if @p accountID is the
 *         issuer and has no MPToken; tecOBJECT_NOT_FOUND if a non-issuer has
 *         no MPToken; tecHAS_OBLIGATIONS if the MPToken still holds value
 *         (see MPTokenEntry::hasObligations()); otherwise an error from
 *         authorizeMPToken()
 */
[[nodiscard]] TER
removeEmptyHolding(
    ApplyViewContext ctx,
    AccountID const& accountID,
    MPTIssue const& mptIssue,
    beast::Journal journal);

//------------------------------------------------------------------------------
//
// Escrow operations (MPT-specific)
//
//------------------------------------------------------------------------------

/**
 * Locks @p saAmount of an MPT for an escrow: moves it from the holder's
 * MPTAmount to the holder's LockedAmount, and adds it to the issuance's
 * LockedAmount. The issuance's OutstandingAmount does not change.
 *
 * @param view The apply view to modify.
 * @param uGrantorID The holder that funds the escrow. Must not be the issuer.
 * @param saAmount The MPT amount to lock.
 * @param j Journal for logging.
 * @return tesSUCCESS, tecOBJECT_NOT_FOUND if the issuance or the holder's
 *         MPToken does not exist, or tecINTERNAL if @p uGrantorID is the
 *         issuer or a locked amount would overflow
 */
TER
lockEscrowMPT(
    ApplyView& view,
    AccountID const& uGrantorID,
    STAmount const& saAmount,
    beast::Journal j);

/**
 * Releases an escrowed MPT amount: removes @p grossAmount from the grantor's
 * LockedAmount and from the issuance's LockedAmount, and credits
 * @p netAmount to the grantee. If the grantee is the issuer, the issuance's
 * OutstandingAmount decreases instead. A transfer fee is the difference
 * between @p grossAmount and @p netAmount.
 *
 * @param view The apply view to modify.
 * @param uGrantorID The holder that funded the escrow. Must not be the issuer.
 * @param uGranteeID The account that receives the funds.
 * @param netAmount The amount the grantee receives.
 * @param grossAmount The amount that was locked.
 * @param j Journal for logging.
 * @return tesSUCCESS, tecOBJECT_NOT_FOUND if the issuance or an MPToken does
 *         not exist, or tecINTERNAL if @p uGrantorID is the issuer or an
 *         amount would underflow or overflow
 */
TER
unlockEscrowMPT(
    ApplyView& view,
    AccountID const& uGrantorID,
    AccountID const& uGranteeID,
    STAmount const& netAmount,
    STAmount const& grossAmount,
    beast::Journal j);

TER
checkCreateMPT(
    xrpl::ApplyView& view,
    xrpl::MPTIssue const& mptIssue,
    xrpl::AccountID const& holder,
    SLE::Ref sponsorSle,
    std::uint32_t flags,
    beast::Journal j);

TER
checkCreateMPT(
    xrpl::ApplyView& view,
    xrpl::MPTIssue const& mptIssue,
    xrpl::AccountID const& holder,
    beast::Journal j);

//------------------------------------------------------------------------------
//
// MPT Overflow related
//
//------------------------------------------------------------------------------

/**
 * MaximumAmount doesn't exceed 2**63-1
 */
std::int64_t
maxMPTAmount(SLE const& sleIssuance);

/**
 * std::nullopt if the issuance doesn't exist.
 */
std::optional<std::int64_t>
maxMPTAmount(ReadView const& view, MPTID const& mptID);

/**
 * OutstandingAmount may overflow and available amount might be negative.
 * But available amount is always <= |MaximumAmount - OutstandingAmount|.
 */
std::int64_t
availableMPTAmount(SLE const& sleIssuance);

std::int64_t
availableMPTAmount(ReadView const& view, MPTID const& mptID);

/**
 * Checks for two types of OutstandingAmount overflow during a send operation.
 * 1.  **Direct directSendNoFee (Overflow: No):** A true overflow check when
 * `OutstandingAmount > MaximumAmount`. This threshold is used for direct
 * directSendNoFee transactions that bypass the payment engine.
 * 2.  **accountSend & Payment Engine (Overflow: Yes):** A temporary overflow
 * check when `OutstandingAmount > UINT64_MAX`. This higher threshold is used
 * for `accountSend` and payments processed via the payment engine, whose
 * reverse pass may issue before it redeems.
 *
 * In both cases a single `sendAmount > MaximumAmount` is rejected. Such a send
 * can never settle: redemptions within the transaction are bounded by the
 * outstanding amount, so the final OutstandingAmount would exceed the cap.
 */
bool
isMPTOverflow(
    std::int64_t sendAmount,
    std::uint64_t outstandingAmount,
    std::int64_t maximumAmount,
    AllowMPTOverflow allowOverflow);

/**
 * Determine funds available for an issuer to sell in an issuer owned offer.
 * Issuing step, which could be either MPTEndPointStep last step or BookStep's
 * TakerPays may overflow OutstandingAmount. Redeeming step, in BookStep's
 * TakerGets redeems the offer's owner funds, essentially balancing out
 * the overflow, unless the offer's owner is the issuer.
 */
[[nodiscard]] STAmount
issuerFundsToSelfIssue(ReadView const& view, MPTIssue const& issue);

/**
 * Facilitate tracking of MPT sold by an issuer owning MPT sell offer.
 * See ApplyView::issuerSelfDebitHookMPT().
 *
 * `amount` may be 0. BookStep removes an offer whose fee-adjusted funded
 * output is 0, but other clips (for example MaximumAmount via limitStepIn)
 * can still consume a zero slice of a funded remainder. The hook must
 * accept 0: first call still snapshots origBalance; a zero debit adds
 * nothing to selfDebit.
 */
void
issuerSelfDebitHookMPT(ApplyView& view, MPTIssue const& issue, std::uint64_t amount);

}  // namespace xrpl
