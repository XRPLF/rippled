#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/MPTokenIssuanceEntry.h>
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

/**
 * Returns true if the issuer locked the whole MPT issuance (lsfMPTLocked).
 *
 * @param view The ledger to read.
 * @param mptIssue The MPT whose issuance is checked.
 * @return `true` if the issuance exists and is locked, `false` if it is not
 *         locked or does not exist.
 */
[[nodiscard]] bool
isGlobalFrozen(ReadView const& view, MPTIssue const& mptIssue);

/**
 * Returns true if the issuer locked the whole MPT issuance (lsfMPTLocked).
 *
 * @param issuanceSle The MPTokenIssuance SLE.
 * @return `true` if the issuance is locked.
 *
 * @pre @p issuanceSle is an ltMPTOKEN_ISSUANCE SLE.
 */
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

[[nodiscard]] bool
isIndividualFrozen(SLE const& mptSle);

/**
 * Returns true if @p account cannot send or receive tokens of @p mptIssue
 * because a freeze applies. This is the complete check callers should use
 * before moving MPT value: it combines
 * @ref isGlobalFrozen(ReadView const&, MPTIssue const&) (issuance-level lock),
 * @ref isIndividualFrozen (per-holder lock bit), and the transitive
 * vault pseudo-account check (if @p mptIssue is a vault share, the underlying
 * asset is checked, and so on recursively up to @c maxAssetCheckDepth).
 *
 * The @c SLE overload takes an already-loaded ltMPTOKEN or ltMPTOKEN_ISSUANCE
 * ledger entry; for ltMPTOKEN it can skip the per-holder individual-lock lookup.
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
 * SLE overload: pass an already-loaded ltMPTOKEN (holder row) or
 * ltMPTOKEN_ISSUANCE to reuse it for the freeze checks and avoid re-reading
 * the same object. For an ltMPTOKEN, @p sle is used directly for the
 * individual-lock check and the issuance is read once for global-freeze and
 * vault-pseudo-account. For an ltMPTOKEN_ISSUANCE, @p sle is used directly
 * for global-freeze and vault-pseudo-account, and the caller's holder row is
 * read for the individual-lock check.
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
 * Returns the MPT transfer fee as a Rate. The Rate specifies the fee as
 * fractions of 1 billion. For example, a 1% transfer fee is represented as
 * 1,010,000,000. TransferFee is in tenths of a basis point.
 *
 * @param view The ledger to read.
 * @param issuanceID The MPTokenIssuanceID of the MPTokenIssuance object.
 * @return The transfer rate, or parity if the issuance does not exist or has
 *         no TransferFee.
 */
[[nodiscard]] Rate
transferRate(ReadView const& view, MPTID const& issuanceID);

//------------------------------------------------------------------------------
//
// Holding checks (MPT-specific)
//
//------------------------------------------------------------------------------

/**
 * Checks whether a holding of an MPT may be added.
 *
 * @param view The ledger to read.
 * @param mptIssue The MPT to hold.
 * @return tesSUCCESS if a holding may be added, tecOBJECT_NOT_FOUND if the
 *         issuance does not exist, or tecNO_AUTH if lsfMPTCanTransfer is not
 *         set on the issuance.
 */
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
 * @param sleShareIssuance  MPTokenIssuance entry for the vault share token.
 * @param sleHolding        SLE referenced by sfReferenceHolding.
 * @return The underlying Asset (MPTIssue or Issue).
 */
[[nodiscard]] Asset
assetOfHolding(MPTokenIssuanceEntryR const& sleShareIssuance, SLE const& sleHolding);

/**
 * @copydoc assetOfHolding(MPTokenIssuanceEntryR const&, SLE const&)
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
 * @return tesSUCCESS if the transfer is allowed, tecOBJECT_NOT_FOUND if the
 *         issuance does not exist, tecNO_AUTH if lsfMPTCanTransfer is not set
 *         (or the underlying asset of a vault share cannot be transferred),
 *         tefINTERNAL if sfReferenceHolding points to a missing entry, or
 *         tecINTERNAL if @p depth reaches kMaxAssetCheckDepth.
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
 * @return tesSUCCESS if trading is allowed, tecOBJECT_NOT_FOUND if an MPT
 *         issuance does not exist, tecNO_PERMISSION if lsfMPTCanTrade is not
 *         set (or the underlying asset of a vault share cannot be traded),
 *         tefINTERNAL if sfReferenceHolding points to a missing entry, or
 *         tecINTERNAL if @p depth reaches kMaxAssetCheckDepth.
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

TER
lockEscrowMPT(
    ApplyView& view,
    AccountID const& uGrantorID,
    STAmount const& saAmount,
    beast::Journal j);

TER
unlockEscrowMPT(
    ApplyView& view,
    AccountID const& uGrantorID,
    AccountID const& uGranteeID,
    STAmount const& netAmount,
    STAmount const& grossAmount,
    beast::Journal j);

TER
createMPToken(
    ApplyView& view,
    MPTID const& mptIssuanceID,
    AccountID const& account,
    SLE::Ref sponsorSle,
    std::uint32_t const flags);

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
 * Returns the issuance's MaximumAmount. It never exceeds 2**63-1.
 *
 * @param sleIssuance The MPTokenIssuance SLE.
 * @return The MaximumAmount, or the protocol maximum if the field is absent.
 */
std::int64_t
maxMPTAmount(SLE const& sleIssuance);

/**
 * Returns the MaximumAmount of an issuance, looked up by ID.
 *
 * @param view The ledger to read.
 * @param mptID The MPTokenIssuanceID.
 * @return The MaximumAmount, or std::nullopt if the issuance does not exist.
 */
std::optional<std::int64_t>
maxMPTAmount(ReadView const& view, MPTID const& mptID);

/**
 * Returns how much of an issuance can still be issued: its maximum amount
 * minus OutstandingAmount.
 *
 * OutstandingAmount may overflow, so the result might be negative. It is
 * always <= |MaximumAmount - OutstandingAmount|.
 *
 * @param view The ledger to read.
 * @param mptID The MPTokenIssuanceID.
 * @return The amount still available to issue.
 * @throws std::runtime_error (tecINTERNAL) if the issuance does not exist.
 */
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
 *
 * @param view The ledger to read.
 * @param issue The MPT the issuer sells.
 * @return The amount the issuer may still self-issue, or zero if the issuance
 *         does not exist.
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
 *
 * @param view The ledger to update.
 * @param issue The MPT the issuer sold.
 * @param amount The amount of the MPT the issuer sold.
 * @throws std::runtime_error (tecINTERNAL) if the issuance does not exist.
 */
void
issuerSelfDebitHookMPT(ApplyView& view, MPTIssue const& issue, std::uint64_t amount);

}  // namespace xrpl
