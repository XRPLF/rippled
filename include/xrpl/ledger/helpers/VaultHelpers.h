#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/UintTypes.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>
#include <vector>

namespace xrpl {

class STTx;

/**
 * @brief Return the Vault's current assets total.
 *
 * FixedPrecision Vaults return AssetsAvailable plus AssetsDeployed, with no
 * rounding to the asset's 16-digit precision: the sum is exact at Number's
 * active 19-digit mantissa width (the large mantissa range, enabled by
 * featureSingleAssetVault or featureLendingProtocol), rounds Downward regardless of the
 * caller's ambient mode beyond that, and is not rounded to match the cached
 * sfAssetsTotal field. Legacy and CashBasis Vaults return the stored
 * AssetsTotal.
 *
 * @param vault The vault SLE.
 * @return The current assets total.
 */
[[nodiscard]] Number
getAssetsTotal(SLE::ConstRef vault);

/**
 * Interest the vault's accruing loans have earned since each last settled,
 * capped by the sfUnearnedInterest budget still left to recognize.
 *
 * Each loan earns at its own rate from its own sfLastAccrualTime, so the sum
 * at a close time t is sfAccrualRate * t - sfAccrualAnchor. sfAssetsTotal only
 * holds interest a loan event has recognized; adding this back at read time
 * recognizes interest continuously as it is earned, without writing to
 * sfAssetsTotal outside the loan transactions.
 *
 * Rounded down so that sfAssetsTotal plus it lands on the grid sfAssetsTotal
 * is stored on. Returns zero when nothing is accruing: no rate, no budget
 * left, or a vault whose accounting method is not accrual.
 */
[[nodiscard]] Number
vaultAccruedInterest(ReadView const& view, SLE::ConstRef vault);

/**
 * The side of a deal a struck price converts: deposits price at the assets
 * total, withdrawals net of the unrealized loss, as deals outside a struck window do.
 */
enum class DealSide : bool { Deposit, Withdrawal };

/**
 * The interest recognition method of a vault.
 *
 * Returns sfAccountingMethod where it is present. A vault created before
 * featureVaultContinuousAccrual carries no such field, so the method is derived
 * from its schema version instead: CashBasis and FixedPrecision recognize
 * interest as it is collected, and anything older is Legacy, which recognizes a
 * loan's whole-life interest at origination. Every vault that exists today
 * therefore resolves without being touched.
 */
[[nodiscard]] std::uint8_t
getAccountingMethod(SLE::ConstRef vault);

/**
 * Whether a rolling vault is inside a dealing window at this close time.
 *
 * A rolling vault deals in [SubscriptionDate + k * DealingInterval,
 * SubscriptionDate + k * DealingInterval + DealingWindow) for integer k >= 0.
 * Returns true for any vault that is not rolling, which has no windows to be
 * outside of, and false before the first window opens.
 */
[[nodiscard]] bool
inDealingWindow(ReadView const& view, SLE::ConstRef vault);

/**
 * End of the dealing window containing this close time.
 *
 * Only meaningful when inDealingWindow is true for a rolling vault; it is the
 * sfStruckUntil written when a window's price is struck.
 */
[[nodiscard]] std::uint32_t
dealingWindowEnd(ReadView const& view, SLE::ConstRef vault);

/**
 * The price every deal of one side in the current window converts at, in
 * vault asset per share, or nullopt when no struck price governs this ledger.
 *
 * Returns a price only for a rolling vault inside a window whose sfStruckUntil
 * matches that window's end. Accrual continues underneath it: the dealing price
 * is frozen for the window, the accounting is not.
 */
[[nodiscard]] std::optional<Number>
struckPriceInForce(ReadView const& view, SLE::ConstRef vault, DealSide side);

/**
 * Strike the price for the current window if it has not been struck yet.
 *
 * Called by the first deposit or withdrawal of a window. Does nothing for a
 * vault that is not rolling, outside a window, or where this window's price is
 * already struck, so it is safe to call unconditionally.
 */
void
strikeWindowPrice(ApplyView& view, SLE::Ref vault, SLE::ConstRef issuance);

/**
 * Strike the current window's prices again from the vault's state now, when
 * a price is in force for it. Called by LoanManage after an impairment, its
 * reversal or a default changes the vault's value, so a deal later in the
 * window does not convert at a price struck before the change.
 */
void
refreshStruckPrice(ApplyView& view, SLE::Ref vault);

/**
 * @brief A change to a FixedPrecision Vault's balances.
 */
struct VaultBalanceChange
{
    /**
     * Signed change to AssetsAvailable. Must be the exact amount moved on the
     * Vault pseudo-account in the same transaction. Absent means no cash
     * moved; adjustVaultBalances then uses zero of the Vault's own asset.
     */
    std::optional<STAmount> cash = std::nullopt;

    /**
     * Signed change to AssetsDeployed: open Loan principal, exact.
     */
    Number deployed = 0;

    /**
     * Signed change to scheduled, unpaid interest (YieldUnrealized), exact.
     */
    Number yield = 0;

    /**
     * Signed change to impaired principal (LossUnrealized), exact.
     */
    Number loss = 0;
};

/**
 * @brief Apply a balance change to a FixedPrecision Vault. The only writer of
 * AssetsAvailable, AssetsDeployed, AssetsTotal, YieldUnrealized and
 * LossUnrealized on these Vaults after creation.
 *
 * @param vault The vault SLE. Must be FixedPrecision.
 * @param change The balance change to apply.
 * @param j Journal for logging the fatal (tefBAD_LEDGER) case.
 *
 * @return tesSUCCESS; tecLIMIT_EXCEEDED if LossUnrealized would exceed
 *         AssetsDeployed; tefBAD_LEDGER if AssetsAvailable, AssetsDeployed,
 *         LossUnrealized or YieldUnrealized would become negative.
 */
[[nodiscard]] TER
adjustVaultBalances(SLE::Ref vault, VaultBalanceChange const& change, beast::Journal j);

/**
 * @brief Apply a signed cash movement to a Vault of any version. FixedPrecision
 * Vaults go through adjustVaultBalances; Legacy and CashBasis Vaults add the
 * amount to both AssetsTotal and AssetsAvailable.
 *
 * @param vault The vault SLE.
 * @param delta Signed change to AssetsAvailable; the exact amount moved on the
 *              Vault pseudo-account.
 * @param j Journal passed through to adjustVaultBalances.
 *
 * @return tesSUCCESS, or the adjustVaultBalances error for FixedPrecision Vaults.
 */
[[nodiscard]] TER
adjustVaultCash(SLE::Ref vault, STAmount const& delta, beast::Journal j);

/**
 * Return the Vault's current live exponent.
 *
 * Legacy and CashBasis Vaults use the exponent of AssetsTotal. FixedPrecision
 * Vaults use max(base exponent, exponent of AssetsTotal): the grid is never
 * finer than -Scale and coarsens once AssetsTotal outgrows 16 digits there.
 */
[[nodiscard]] int
getVaultScale(SLE::ConstRef vault);

/**
 * Return the Vault's base exponent.
 *
 * Legacy and CashBasis Vaults use their current live exponent. FixedPrecision
 * Vaults use -Scale, or 0 for integral assets.
 */
[[nodiscard]] int
getVaultBaseScale(SLE::ConstRef vault);

/**
 * Round an amount at the Vault's posterior live exponent.
 */
[[nodiscard]] STAmount
roundToPosteriorVaultScale(
    SLE::ConstRef vault,
    STAmount const& amount,
    Number::RoundingMode roundingMode);

namespace detail {

/**
 * Return the Vault's posterior live exponent after applying an unrounded delta.
 */
[[nodiscard]] int
getPosteriorVaultScale(SLE::ConstRef vault, STAmount const& delta);

/**
 * Shared grid-floor core of getVaultScale / getPosteriorVaultScale /
 * getPosteriorBrokerCoverScale: baseScale when reference is zero, otherwise
 * max(baseScale, scale(reference, asset)), rounded Downward regardless of
 * the caller's ambient rounding mode.
 */
[[nodiscard]] int
liveScale(Number const& reference, Asset const& asset, int baseScale);

/**
 * Shared core of getPosteriorVaultScale and getPosteriorBrokerCoverScale:
 * the exponent reference + delta would have under version's live-scale rule
 * (floored at baseScale for FixedPrecision, unbounded for Legacy/CashBasis).
 *
 * @param version The Vault's LEVersion.
 * @param asset The Vault's underlying asset.
 * @param baseScale The Vault's base exponent; unused outside the
 *                   FixedPrecision case.
 * @param reference The balance the delta is applied to (AssetsAvailable,
 *                   AssetsTotal, or a LoanBroker's CoverAvailable).
 * @param delta The unrounded change to reference.
 */
[[nodiscard]] int
posteriorAssetScale(
    VaultVersion version,
    Asset const& asset,
    int baseScale,
    Number const& reference,
    Number const& delta);

/**
 * Shared core of creditToPosteriorAvailableScale and
 * creditToPosteriorBrokerCoverScale: floors reference + raw at the sum's
 * own live scale (never finer than baseScale) and returns the difference
 * from reference, so the delta applied is exactly what moves reference onto
 * the floored sum. See creditToPosteriorAvailableScale's doc for why the
 * sum, not raw alone, must be floored. raw is the exact amount; it is not
 * rounded on its own before being added to reference. The sum and its scale
 * are computed once, in roundingMode, so a Downward credit is always
 * between zero and raw.
 */
[[nodiscard]] STAmount
creditToPosteriorScale(
    Asset const& asset,
    Number const& reference,
    int baseScale,
    Number const& raw,
    Number::RoundingMode roundingMode);

}  // namespace detail

/**
 * Round a FixedPrecision cash inflow (LoanPay's credit, LoanManage's
 * default cover credit) into AssetsAvailable, never AssetsTotal, which is
 * a derived cache, by flooring the sum rather than the delta:
 * credit equals floor16(AssetsAvailable + raw) minus AssetsAvailable, never
 * finer than the Vault's base exponent (-Scale).
 *
 * Flooring only the delta at its own posterior grid is not enough: the sum
 * can still need a 17th digit when AssetsAvailable is off the coarser grid
 * right after crossing a power of ten. Example at Scale 6: AssetsAvailable
 * equals 9999999999.999999 (16 digits already) and a credit of 0.000011
 * floors to 0.00001 on its own (finer) grid, but 9999999999.999999 plus
 * 0.00001 equals 10000000000.000009, which still needs 17 digits. Flooring
 * the sum instead, floor16(9999999999.999999 + 0.000011) minus
 * 9999999999.999999, is exact by construction, since STAmount's own
 * 16-digit canonical form of the sum is what gets subtracted from.
 *
 * raw is taken as an exact Number: rounding it to 16 digits before adding
 * it to AssetsAvailable could drop a tail that moves the floored sum.
 */
[[nodiscard]] STAmount
creditToPosteriorAvailableScale(
    SLE::ConstRef vault,
    Number const& raw,
    Number::RoundingMode roundingMode);

/**
 * Open-zone capacity ceiling: 9 * 10^(15 + baseScale).
 *
 * Defined only for FixedPrecision Vaults, where this is 9 * 10^(15 - P).
 */
[[nodiscard]] Number
getVaultOpenLimit(SLE::ConstRef vault);

/**
 * Check whether amount is an admissible optional inflow.
 *
 * Legacy and CashBasis Vaults always succeed. FixedPrecision Vaults must
 * remain at their base scale after applying the rounded amount, and the
 * posterior capacity (AssetsTotal + YieldUnrealized + rounded amount) must
 * stay within the Open zone.
 *
 * The amount is rounded toward zero at the posterior live exponent.
 */
[[nodiscard]] TER
checkOptionalVaultInflow(SLE::ConstRef vault, STAmount const& amount);

/**
 * Open-zone capacity after adding roundedAmount: AssetsTotal + YieldUnrealized
 * + roundedAmount, computed TowardsZero regardless of the caller's ambient
 * rounding mode. Defined only for FixedPrecision Vaults.
 *
 * Shared by checkOptionalVaultInflow and LoanSet's loan-origination capacity
 * check, which pair this formula with different scale checks (posterior vs.
 * current), so only the capacity formula itself -- not the whole check -- is
 * shared here.
 *
 * @param vault The vault SLE. Must be FixedPrecision.
 * @param roundedAmount The amount to add, already rounded to the relevant
 *                       posterior or base scale by the caller.
 */
[[nodiscard]] Number
vaultOpenZoneCapacity(SLE::ConstRef vault, Number const& roundedAmount);

/**
 * The vault's net asset value: sfAssetsTotal, interest accrued since the last
 * settlement and the value of its positions, less sfLossUnrealized.
 *
 * @param view The ledger to read.
 * @param vault The vault SLE.
 * @return NAV in units of the vault asset.
 */
[[nodiscard]] Number
vaultNetAssetValue(ReadView const& view, SLE::ConstRef vault);

/**
 * From the perspective of a vault, return the number of shares to give
 * depositor when they offer a fixed amount of assets. Note, since shares are
 * MPT, this number is integral and always truncated in this calculation.
 *
 * @param view The ledger view, for interest accrued since the last settlement
 *             and a rolling vault's struck price.
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param assets The amount of assets to convert.
 *
 * @return The number of shares, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
assetsToSharesDeposit(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets);

/**
 * From the perspective of a vault, return the number of assets to take from
 * depositor when they receive a fixed amount of shares. Note, since shares are
 * MPT, they are always an integral number.
 *
 * @param view The ledger view, for interest accrued since the last settlement
 *             and a rolling vault's struck price.
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param shares The amount of shares to convert.
 *
 * @return The number of assets, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
sharesToAssetsDeposit(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares);

/**
 * Adjusts a requested asset change (delta) to match the decimal scale of the
 * updated total vault assets. This ensures sfAssetsTotal, sfAssetsAvailable,
 * and the actual asset transfer change by the exact same representable amount.
 *
 * Rounding strategy:
 * - Legacy/CashBasis debits (withdrawals): rounds down the magnitude of delta
 *   on the new scale to prevent paying out more than requested.
 * - Legacy/CashBasis credits: floors the resulting total asset balance and
 *   returns the difference from the current total.
 * - FixedPrecision credits only (VaultDeposit): rounds the delta toward zero
 *   at the scale getAssetsTotal (AssetsAvailable + AssetsDeployed, derived,
 *   not the stored AssetsTotal cache) would have after applying delta.
 *   FixedPrecision outflows (VaultWithdraw, VaultClawback) never call this;
 *   they use clampVaultOutflow instead.
 *
 * Key rules:
 * - The returned magnitude never exceeds the magnitude of delta.
 * - Returns tecPRECISION_LOSS if the change is smaller than 1 ULP of the target scale
 *   (prevents share operations when totals cannot change).
 * - For integer assets (XRP, MPT), rounding is a no-op.
 *
 * @param vault The vault ledger entry.
 * @param delta The requested signed change to sfAssetsTotal.
 * @return The rounded, positive magnitude, or tecPRECISION_LOSS if the
 *         change is below representable precision.
 */
[[nodiscard]] std::expected<STAmount, TER>
clampToAssetsTotalScale(SLE::ConstRef vault, STAmount const& delta);

/**
 * Outflow clamp dispatcher for VaultWithdraw and VaultClawback: rounds a
 * negative delta to the scale appropriate for the Vault's version -- for
 * FixedPrecision, at AssetsAvailable's own posterior scale (the balance the
 * cash actually leaves); for Legacy/CashBasis, clampToAssetsTotalScale --
 * so both call sites share one dispatch point. Same tecPRECISION_LOSS and
 * integral-asset and magnitude-never-exceeds-delta rules as
 * clampToAssetsTotalScale.
 *
 * @param vault The vault ledger entry.
 * @param delta The requested signed outflow (negative).
 * @return The rounded, positive magnitude, or tecPRECISION_LOSS if the
 *         change is below representable precision.
 */
[[nodiscard]] std::expected<STAmount, TER>
clampVaultOutflow(SLE::ConstRef vault, STAmount const& delta);

/**
 * Returns the Vault's base exponent for asset at scale, before a Vault
 * object exists to read it from: 0 for an integral asset, -scale otherwise.
 * Used by VaultCreate::preclaim, which only has the proposed Scale field,
 * not yet a Vault SLE; getVaultBaseScale is the post-creation equivalent.
 *
 * @param asset The (prospective) Vault's underlying asset.
 * @param scale The (prospective) Vault's sfScale value, ignored for
 *              integral assets.
 */
[[nodiscard]] int
vaultBaseScale(Asset const& asset, std::uint8_t scale);

/**
 * Returns true iff value is exactly representable both as an STAmount of
 * asset and on the base grid at baseScale (no precision lost rounding
 * TowardsZero at baseScale). Returns false, rather than throwing, for a value
 * out of range for the asset. Shared representability check for
 * VaultCreate::preclaim, VaultSet::preclaim and LoanBrokerSet::preclaim's
 * AssetsMaximum / DebtMaximum / cover-rate field checks.
 *
 * @param asset The vault's underlying asset.
 * @param value The value to check.
 * @param baseScale The vault's base exponent (see vaultBaseScale /
 *                  getVaultBaseScale).
 */
[[nodiscard]] bool
isOnVaultBaseGrid(Asset const& asset, Number const& value, int baseScale);

/**
 * Checks that a requested AssetsMaximum is exactly representable on the
 * Vault's base grid, otherwise associateAsset would silently round the cap
 * the owner asked for. Used by VaultSet::preclaim on an existing Vault.
 *
 * @param vault The vault ledger entry.
 * @param amount The requested AssetsMaximum.
 * @return tesSUCCESS, or tecPRECISION_LOSS if amount is not representable.
 */
[[nodiscard]] TER
checkAssetsMaximum(SLE::ConstRef vault, Number const& amount);

/**
 * Controls whether to truncate shares instead of rounding.
 */
enum class TruncateShares : bool { No = false, Yes = true };

/**
 * Controls whether the withdraw conversion helpers
 * (assetsToSharesWithdraw and sharesToAssetsWithdraw) subtract
 * sfLossUnrealized from sfAssetsTotal before computing the exchange rate.
 * The default (No) applies the standard discounted rate; Yes is used when
 * the redeemer is the sole remaining shareholder.
 */
enum class WaiveUnrealizedLoss : bool { No = false, Yes = true };

/**
 * Returns the assets backing outstanding shares for a withdrawal:
 * sfAssetsTotal minus sfLossUnrealized, or sfAssetsTotal alone when the
 * unrealized loss is waived. Used by assetsToSharesWithdraw and
 * sharesToAssetsWithdraw as the numerator of the share/asset exchange rate.
 *
 * @param view The ledger view, for interest accrued since the last settlement.
 * @param vault The vault SLE.
 * @param waive Whether to skip subtracting the unrealized loss.
 */
[[nodiscard]] Number
assetsTotalForWithdrawal(ReadView const& view, SLE::ConstRef vault, WaiveUnrealizedLoss waive);

/**
 * Reject a cash outflow that is dust (see debitIsNonZeroDust) or whose check
 * overflows Number, which is easy to hit with a large Scale.
 *
 * @param vault The vault SLE.
 * @param amount The amount to debit.
 * @param j Journal for the debug log.
 * @param name Transaction name used as the log prefix.
 *
 * @return tesSUCCESS; tecPRECISION_LOSS if amount is dust; tecPATH_DRY if the
 *         check overflows. Overflow means the transaction cannot apply, but
 *         ledger state is still consistent.
 */
[[nodiscard]] TER
checkDebitNotDust(
    SLE::ConstRef vault,
    Number const& amount,
    beast::Journal j,
    std::string_view name);

/**
 * From the perspective of a vault, return the number of shares to demand from
 * the depositor when they ask to withdraw a fixed amount of assets. Since
 * shares are MPT this number is integral, and it will be rounded to nearest
 * unless explicitly requested to be truncated instead.
 *
 * @param view The ledger view, for interest accrued since the last settlement
 *             and a rolling vault's struck price.
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param assets The amount of assets to convert.
 * @param truncate Whether to truncate instead of rounding.
 * @param waive Whether to waive the unrealized-loss discount when computing
 *              the exchange rate. A waived conversion also skips a rolling
 *              vault's struck price, which is net of that loss.
 *
 * @return The number of shares, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
assetsToSharesWithdraw(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    TruncateShares truncate = TruncateShares::No,
    WaiveUnrealizedLoss waive = WaiveUnrealizedLoss::No);

/**
 * From the perspective of a vault, return the number of assets to give the
 * depositor when they redeem a fixed amount of shares. Note, since shares are
 * MPT, they are always an integral number.
 *
 * @param view The ledger view, for interest accrued since the last settlement
 *             and a rolling vault's struck price.
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param shares The amount of shares to convert.
 * @param waive Whether to waive (i.e. not subtract) the vault's unrealized
 *              loss when computing the exchange rate. A waived conversion
 *              also skips a rolling vault's struck price, which is net of
 *              that loss.
 *
 * @return The number of assets, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
sharesToAssetsWithdraw(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    WaiveUnrealizedLoss waive = WaiveUnrealizedLoss::No);

/**
 * Returns true iff account holds all of the vault's outstanding shares,
 * i.e. is the sole remaining shareholder. Returns false if the account
 * holds no shares or fewer than the total outstanding.
 *
 * @param view The ledger view.
 * @param account The candidate sole shareholder.
 * @param issuance The MPTokenIssuance SLE for the vault's shares; provides
 *                 both the share MPTID and the outstanding-amount total.
 */
[[nodiscard]] bool
isSoleShareholder(ReadView const& view, AccountID const& account, SLE::ConstRef issuance);

/**
 * The assets-to-shares and shares-to-assets conversions for one share class of a
 * vault with tranches. Each takes the class's issuance and the class's value in
 * place of the vault's sfShareMPTID and sfAssetsTotal; the overloads above call
 * these with the vault's own values.
 *
 * @param classTotal The class's value, from vaultClassValue.
 */
[[nodiscard]] std::optional<STAmount>
assetsToSharesDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    Number const& classTotal);

[[nodiscard]] std::optional<STAmount>
sharesToAssetsDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Number const& classTotal);

[[nodiscard]] std::optional<STAmount>
assetsToSharesWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    TruncateShares truncate,
    Number const& classTotal);

[[nodiscard]] std::optional<STAmount>
sharesToAssetsWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Number const& classTotal);

/**
 * A share class of a vault: the equity share (sfShareMPTID, `tranche` empty) or
 * the debt class at index `tranche` of sfTranches, most senior first.
 */
struct VaultClass
{
    MPTID share;
    std::optional<std::size_t> tranche;
};

/**
 * Returns the class whose issuance is `share`, or nullopt when `share` is not
 * one of the vault's classes.
 */
[[nodiscard]] std::optional<VaultClass>
vaultClassOf(SLE::ConstRef vault, MPTID const& share);

/**
 * Returns the class a vault transaction names: its sfShareMPTID, else its
 * sfAmount when that is a share of the vault, else the equity class. Returns
 * nullopt when sfShareMPTID is not a class of the vault, or names a different
 * class than a share-denominated sfAmount.
 */
[[nodiscard]] std::optional<VaultClass>
vaultClassForTx(SLE::ConstRef vault, STTx const& tx);

/**
 * Returns a debt class's claim at `now`: its principal and accrued coupon plus
 * the simple interest on its principal since `accrualTime`.
 */
[[nodiscard]] Number
trancheClaim(STObject const& tranche, std::uint32_t accrualTime, NetClock::time_point now);

/**
 * Returns every class's value under the waterfall over `gross`: each debt class
 * takes the lesser of its claim and what remains, most senior first, and the
 * equity class takes the rest. Debt classes in order, the equity class last.
 */
[[nodiscard]] std::vector<Number>
vaultClassValues(SLE::ConstRef vault, NetClock::time_point now, Number const& gross);

/**
 * Returns one class's value under the waterfall over `gross`.
 */
[[nodiscard]] Number
vaultClassValue(
    SLE::ConstRef vault,
    VaultClass const& vaultClass,
    NetClock::time_point now,
    Number const& gross);

/**
 * Moves the coupon accrued since sfTrancheAccrualTime into each debt class's
 * sfInterestAccrued and sets sfTrancheAccrualTime to `now`. No class's value
 * changes.
 */
void
settleTranches(SLE::Ref vault, NetClock::time_point now);

/**
 * Returns each debt class's coverage margin over sfAssetsTotal - sfLossUnrealized:
 * the value its sfSubordinationMinimum allows above it, less its claim and every
 * more senior claim.
 */
[[nodiscard]] std::vector<Number>
trancheMargins(SLE::ConstRef vault, NetClock::time_point now);

/**
 * Returns true when, with assets deployed (sfAssetsTotal above sfAssetsAvailable),
 * some coverage margin is negative and lower than in `before`.
 */
[[nodiscard]] bool
trancheCoverageBreached(
    SLE::ConstRef vault,
    std::vector<Number> const& before,
    NetClock::time_point now);

/**
 * Returns a class's value for a withdrawal or clawback: the waterfall over
 * sfAssetsTotal less sfLossUnrealized (unless waived), or that amount itself for
 * a vault without tranches. The view adds the interest accrued since each loan
 * last settled, as assetsTotalForWithdrawal does.
 */
[[nodiscard]] Number
classTotalForWithdrawal(
    ReadView const& view,
    SLE::ConstRef vault,
    VaultClass const& vaultClass,
    NetClock::time_point now,
    WaiveUnrealizedLoss waive);

/**
 * Returns true iff `account` holds every outstanding share of every class of the
 * vault that has shares outstanding.
 */
[[nodiscard]] bool
isSoleHolderOfVault(ReadView const& view, AccountID const& account, SLE::ConstRef vault);

/**
 * Returns true iff no class of the vault other than `share` has shares
 * outstanding.
 */
[[nodiscard]] bool
isOnlyClassOutstanding(ReadView const& view, SLE::ConstRef vault, MPTID const& share);

/**
 * Adds `delta` to the sfPrincipalOutstanding of the debt class at `index`.
 */
void
addTranchePrincipal(SLE::Ref vault, std::size_t index, Number const& delta);

/**
 * Removes the share `redeemed / outstanding` of the principal and accrued coupon
 * of the debt class at `index`; all of both when every share is redeemed.
 */
void
reduceTrancheClaim(
    SLE::Ref vault,
    std::size_t index,
    Number const& redeemed,
    Number const& outstanding);

/**
 * Resolves a Vault's LEVersion.
 *
 * LEVersion is the single point every accounting and rounding helper
 * should call to decide which protocol a Vault follows. It is written
 * at VaultCreate and is not updated afterwards, so a Vault created
 * under an older amendment keeps that behaviour after later amendments
 * activate. Absent sfLEVersion resolves to VaultVersion::Legacy.
 *
 * @param vault The vault SLE.
 *
 * @return The Vault's LEVersion, or VaultVersion::Legacy if the field is
 * absent.
 */
[[nodiscard]] VaultVersion
getVaultVersion(SLE::ConstRef vault);

/**
 * Decodes an already-extracted sfLEVersion value with the same range check as
 * getVaultVersion. Usable from contexts, such as an invariant's ledger-entry
 * snapshot, that keep the field value but not the owning SLE.
 *
 * @param leVersion The value of sfLEVersion, or nullopt if absent.
 *
 * @return The decoded LEVersion, or VaultVersion::Legacy if absent.
 */
[[nodiscard]] VaultVersion
decodeVaultVersion(std::optional<std::uint8_t> leVersion);

/**
 * Resolves which LEVersion a newly-created Vault should get under the
 * currently active amendments. This is the only place that decides Vault
 * version policy; VaultCreate calls it instead of checking amendments
 * directly.
 *
 * @param rules The active ledger rules.
 *
 * @return VaultVersion::FixedPrecision once featureLendingProtocolV1_1,
 * featureLendingProtocolV1_2 and fixCleanup3_4_0 are all enabled;
 * VaultVersion::CashBasis
 * once featureLendingProtocolV1_1 is enabled; VaultVersion::Legacy otherwise.
 */
[[nodiscard]] VaultVersion
getVaultDefaultVersion(Rules const& rules);

/**
 * Whether a Vault created under these rules may use accrual recognition.
 *
 * Requires featureVaultContinuousAccrual and a CashBasis default version: a
 * FixedPrecision Vault derives AssetsTotal from AssetsAvailable plus
 * AssetsDeployed, so accrued interest cannot be credited into it. Also
 * requires fixCleanup3_4_0, under which a loan can only be impaired once it is
 * late, so the period's interest is fully recognized by then; the accrual
 * exposure in loanVaultExposure relies on that.
 *
 * @param rules The active ledger rules.
 */
[[nodiscard]] bool
isAccrualAvailable(Rules const& rules);

/**
 * Resolves the VaultKind of a vault SLE. Returns VaultKind::ClosedEnded or
 * VaultKind::Rolling when sfVaultKind is present and equal to that value;
 * anything else (including an absent field or an unrecognised value) is
 * treated as VaultKind::OpenEnded.
 *
 * @param vault The vault SLE.
 */
[[nodiscard]] VaultKind
getVaultKind(SLE::ConstRef vault);

/**
 * Reads sfVaultKind from a transaction. An absent field resolves to
 * VaultKind::OpenEnded (matching the on-ledger default); any unrecognised
 * value is also treated as VaultKind::OpenEnded, mirroring the SLE overload.
 * Callers that need to reject out-of-range values (e.g. preflight) should
 * gate on isValidVaultKind() first.
 *
 * @param tx The transaction.
 */
[[nodiscard]] VaultKind
getVaultKind(STTx const& tx);

/**
 * Returns true iff sfVaultKind is either absent from @p tx or is present and
 * equal to a recognised VaultKind enumerator. Intended for use in preflight
 * to reject malformed transactions before decoding with getVaultKind().
 *
 * @param tx The transaction.
 */
[[nodiscard]] bool
isValidVaultKind(STTx const& tx);

/**
 * Returns true iff the (SubscriptionDate, RedemptionDate) gap of a
 * closed-ended vault satisfies
 * kMinInvestmentPeriod <= (red - sub) < kMaxInvestmentPeriod. The arithmetic
 * is performed in std::int64_t so that @p sub near UINT32_MAX does not
 * overflow. Shared by VaultCreate::preflight and the ValidVault invariant.
 *
 * @param sub The value of sfSubscriptionDate.
 * @param red The value of sfRedemptionDate.
 */
[[nodiscard]] bool
isValidClosedEndedGap(std::uint32_t sub, std::uint32_t red);

/**
 * Returns the current lifecycle phase of a vault. Open-ended
 * vaults are always NoPhase. For closed-ended vaults the phase is derived
 * from the parent ledger close time and the vault's immutable
 * SubscriptionDate and RedemptionDate.
 *
 * @param view The ledger view whose parent close time is used as the clock.
 * @param vault The vault SLE.
 */
[[nodiscard]] VaultPhase
getVaultPhase(ReadView const& view, SLE::ConstRef vault);

/**
 * Raw-fields overload of getVaultPhase. Derives the phase from an already
 * decomposed vault snapshot: an absent or non-ClosedEnded @p vaultKind
 * resolves to VaultPhase::NoPhase; otherwise the phase is computed from
 * @p subscriptionDate and @p redemptionDate against the view's parent
 * close time using the same boundary semantics as the SLE overload
 * (Subscription is inclusive of now == SubscriptionDate; Investment starts
 * strictly after).
 *
 * @param view The ledger view whose parent close time is used as the clock.
 * @param vaultKind The value of sfVaultKind, or nullopt if absent.
 * @param subscriptionDate The value of sfSubscriptionDate, or nullopt if absent.
 * @param redemptionDate The value of sfRedemptionDate, or nullopt if absent.
 */
[[nodiscard]] VaultPhase
getVaultPhase(
    ReadView const& view,
    std::optional<std::uint8_t> vaultKind,
    std::optional<std::uint32_t> subscriptionDate,
    std::optional<std::uint32_t> redemptionDate);

/**
 * Controls whether checkVaultDomain reports an expired credential as an
 * error. A caller that deletes expired credentials later, in doApply, passes
 * Yes and treats the subject as authorized; a caller with no such cleanup
 * step must keep the error.
 */
enum class SuppressExpired : bool { No = false, Yes = true };

/**
 * Checks that subject belongs to the permissioned domain governing a vault's
 * shares.
 *
 * The domain is read from the share issuance rather than from the vault. Vault
 * shares are issued by the vault's pseudo-account, which cannot grant an
 * authorization explicitly, so domain membership is the only route to being
 * authorized: a vault with no domain set has no authorized participants at
 * all, and every subject fails with tecNO_AUTH.
 *
 * Which accounts to check, and whether to check at all, is left to the caller.
 * This says nothing about vault privacy or about the roles of the accounts.
 *
 * @param view The ledger view.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param subject The account whose domain membership is checked.
 * @param suppressExpired Whether an expired credential counts as authorized.
 *
 * @return tesSUCCESS if the subject is a domain member, otherwise the reason
 * it is not.
 */
[[nodiscard]] TER
checkVaultDomain(
    ReadView const& view,
    SLE::ConstRef issuance,
    AccountID const& subject,
    SuppressExpired suppressExpired);

}  // namespace xrpl
