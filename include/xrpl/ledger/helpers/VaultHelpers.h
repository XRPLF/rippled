#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/TER.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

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
 * @param rules The rules of the ledger the transaction applies to.
 * @param vault The vault SLE. Must be FixedPrecision.
 * @param change The balance change to apply.
 * @param j Journal for logging the fatal (tefBAD_LEDGER) case.
 *
 * @return tesSUCCESS; tecLIMIT_EXCEEDED if LossUnrealized would exceed
 *         AssetsDeployed, or, post-fixLendingProtocolV1_2, if AssetsTotal would pass
 *         the largest amount the asset is able to hold, in which case the
 *         Vault is left unchanged; tefBAD_LEDGER if AssetsAvailable,
 *         AssetsDeployed, LossUnrealized or YieldUnrealized would become
 *         negative.
 * @throws AmountOutOfRange or std::overflow_error pre-fixLendingProtocolV1_2, if
 *         AssetsTotal would pass the largest amount the asset is able to hold.
 */
[[nodiscard]] TER
adjustVaultBalances(
    Rules const& rules,
    SLE::Ref vault,
    VaultBalanceChange const& change,
    beast::Journal j);

/**
 * @brief Apply signed changes to AssetsAvailable and AssetsTotal of a Legacy
 * or CashBasis Vault. The counterpart of adjustVaultBalances for the Vault
 * versions that store AssetsTotal instead of deriving it.
 *
 * AssetsTotal counts what is lent out on top of the cash the Vault holds, so
 * it can pass the largest amount an XRP or MPT asset is able to hold while
 * AssetsAvailable still fits.
 *
 * @param rules The rules of the ledger the transaction applies to.
 * @param vault The vault SLE. Must be Legacy or CashBasis.
 * @param availableDelta Signed change to AssetsAvailable.
 * @param totalDelta Signed change to AssetsTotal.
 * @param j Journal for logging a refused change.
 *
 * @return tesSUCCESS; tecLIMIT_EXCEEDED post-fixLendingProtocolV1_2 if AssetsTotal
 *         would pass the largest amount the asset is able to hold, in which
 *         case the Vault is left unchanged. Pre-fixLendingProtocolV1_2 such a total
 *         is stored, and the transactor's associateAsset call then throws
 *         AmountOutOfRange or std::overflow_error.
 */
[[nodiscard]] TER
adjustVaultAvailableAndTotal(
    Rules const& rules,
    SLE::Ref vault,
    Number const& availableDelta,
    Number const& totalDelta,
    beast::Journal j);

/**
 * @brief Apply a signed cash movement to a Vault of any version. FixedPrecision
 * Vaults go through adjustVaultBalances. Legacy and CashBasis Vaults go
 * through adjustVaultAvailableAndTotal, which adds the amount to both
 * AssetsAvailable and AssetsTotal.
 *
 * @param rules The rules of the ledger the transaction applies to. Passed
 *              through to the helper for the Vault's version.
 * @param vault The vault SLE.
 * @param delta Signed change to AssetsAvailable; the exact amount moved on the
 *              Vault pseudo-account.
 * @param j Journal passed through to the helper for the Vault's version.
 *
 * @return tesSUCCESS, or the error of the helper for the Vault's version.
 */
[[nodiscard]] TER
adjustVaultCash(Rules const& rules, SLE::Ref vault, STAmount const& delta, beast::Journal j);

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
 * creditToPosteriorBrokerCoverScale: rounds reference + raw in roundingMode
 * at the sum's own live scale (never finer than baseScale) and returns the
 * difference from reference, so the delta applied is exactly what moves
 * reference onto the rounded sum. See creditToPosteriorAvailableScale's doc
 * for why the sum, not raw alone, must be rounded. raw is the exact amount; it is not
 * rounded on its own before being added to reference. The sum and its scale
 * are computed once, in roundingMode. A Downward credit is in [0, raw]. An Upward credit is
 * >= raw and lands reference + credit within one unit above the grid point (under two units
 * above raw when reference has digits finer than the grid).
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
 * a derived cache, by rounding the sum rather than the delta in roundingMode:
 * credit equals round16(AssetsAvailable + raw) minus AssetsAvailable, never
 * finer than the Vault's base exponent (-Scale).
 *
 * Flooring only the delta at its own posterior grid is not enough: the sum
 * can still need a 17th digit when AssetsAvailable is off the coarser grid
 * right after crossing a power of ten. Example at Scale 6: AssetsAvailable
 * equals 9999999999.999999 (16 digits already) and a credit of 0.000011
 * floors to 0.00001 on its own (finer) grid, but 9999999999.999999 plus
 * 0.00001 equals 10000000000.000009, which still needs 17 digits. Flooring
 * the sum instead, floor16(9999999999.999999 + 0.000011) minus
 * 9999999999.999999, lands AssetsAvailable on the floored sum, since
 * STAmount's own 16-digit canonical form of the sum is what gets subtracted
 * from.
 *
 * Exact only while the credit fits 16 digits: a 17-digit credit (e.g. Scale
 * 0, above 10^16) is rounded again in roundingMode when stored. Downward,
 * that credits up to one grid step less, and the credit never exceeds raw.
 *
 * raw is taken as an exact Number: rounding it to 16 digits before adding
 * it to AssetsAvailable could drop a tail that moves the rounded sum.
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
 *
 * Caps only optional inflows (VaultDeposit, LoanSet, LoanBrokerCoverDeposit).
 * Mandatory interest, penalty and redirected-fee inflows can push a Vault or
 * its cover past it onto a coarser grid, where credits floor to that grid (a
 * late payment's zero credit rounds up to one step instead) and new LoanSets
 * and deposits are refused until it shrinks.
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
 *
 * AssetsTotal plus the amount can pass the largest amount an XRP or MPT asset
 * is able to hold. Post-fixLendingProtocolV1_2 such an inflow is rejected with
 * tecLIMIT_EXCEEDED. Before it, AmountOutOfRange or std::overflow_error is
 * thrown.
 *
 * @param rules The rules of the ledger the transaction applies to.
 * @param vault The vault SLE.
 * @param amount The inflow to check. Must be in the Vault's asset and not
 *               negative.
 */
[[nodiscard]] TER
checkOptionalVaultInflow(Rules const& rules, SLE::ConstRef vault, STAmount const& amount);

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
 * From the perspective of a vault, return the number of shares to give
 * depositor when they offer a fixed amount of assets. Note, since shares are
 * MPT, this number is integral and always truncated in this calculation.
 *
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param assets The amount of assets to convert.
 * @param rules The ledger rules. fixLendingProtocolV1_2 selects the exact conversion.
 *
 * @return The number of shares, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
assetsToSharesDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    Rules const& rules);

/**
 * From the perspective of a vault, return the number of assets to take from
 * depositor when they receive a fixed amount of shares. Note, since shares are
 * MPT, they are always an integral number.
 *
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param shares The amount of shares to convert.
 * @param rules The ledger rules. fixLendingProtocolV1_2 selects the exact conversion.
 *
 * @return The number of assets, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
sharesToAssetsDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Rules const& rules);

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
 * Controls whether to truncate shares instead of rounding. Ignored under fixLendingProtocolV1_2.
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
 * @param vault The vault SLE.
 * @param waive Whether to skip subtracting the unrealized loss.
 */
[[nodiscard]] Number
assetsTotalForWithdrawal(SLE::ConstRef vault, WaiveUnrealizedLoss waive);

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
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param assets The amount of assets to convert.
 * @param rules The ledger rules. fixLendingProtocolV1_2 selects the exact conversion, which always
 *              truncates and ignores truncate.
 * @param truncate Whether to truncate instead of rounding.
 * @param waive Whether to waive the unrealized-loss discount when computing
 *              the exchange rate.
 *
 * @return The number of shares, or nullopt on error.
 */
[[nodiscard]] std::optional<STAmount>
assetsToSharesWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    Rules const& rules,
    TruncateShares truncate = TruncateShares::No,
    WaiveUnrealizedLoss waive = WaiveUnrealizedLoss::No);

/**
 * From the perspective of a vault, return the number of assets to give the
 * depositor when they redeem a fixed amount of shares. Note, since shares are
 * MPT, they are always an integral number.
 *
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param shares The amount of shares to convert.
 * @param rules The ledger rules. fixLendingProtocolV1_2 selects the exact conversion.
 * @param waive Whether to waive (i.e. not subtract) the vault's unrealized
 *              loss when computing the exchange rate.
 *
 * @return The number of assets, or nullopt on error.
 * @throws std::overflow_error if the payout does not fit the vault asset,
 *         e.g. more shares of an XRP vault than there are drops.
 *         Pre-fixLendingProtocolV1_2 an XRP vault throws AmountOutOfRange
 *         instead, which VaultWithdraw::preclaim does not catch, so the
 *         transaction fails with tefEXCEPTION.
 */
[[nodiscard]] std::optional<STAmount>
sharesToAssetsWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Rules const& rules,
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
 * fixLendingProtocolV1_2 dust exit: shares are the holder's whole balance but not every outstanding
 * share, and convert to zero assets (priced without the unrealized loss) while the vault still
 * has value. They burn for nothing; their value stays with the other holders. Callers check
 * their own request shape; ValidVault re-checks independently. Always false without the fix.
 *
 * @param view The ledger view.
 * @param vault The vault SLE.
 * @param issuance The MPTokenIssuance SLE for the vault's shares.
 * @param holder The account whose shares are burned.
 * @param shares The shares burned.
 * @param j Journal for reading the holder's balance.
 * @return true if the burn is a dust exit: fixLendingProtocolV1_2 is enabled, shares are
 *         the holder's whole balance but not every outstanding share, the vault has value, and
 *         shares convert to zero assets. false otherwise, including when the amendment is not
 *         enabled or the conversion fails.
 */
[[nodiscard]] bool
isDustExit(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    AccountID const& holder,
    STAmount const& shares,
    beast::Journal j);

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
 * @return VaultVersion::FixedPrecision once featureLendingProtocolV1_1, fixCleanup3_4_0, and
 * fixLendingProtocolV1_2 or featureLendingProtocolV1_3 are enabled; VaultVersion::CashBasis
 * once featureLendingProtocolV1_1 is enabled; VaultVersion::Legacy otherwise.
 */
[[nodiscard]] VaultVersion
getVaultDefaultVersion(Rules const& rules);

/**
 * Resolves the VaultKind of a vault SLE. Returns VaultKind::ClosedEnded when
 * sfVaultKind is present and equal to that value; anything else (including an
 * absent field or an unrecognised value) is treated as VaultKind::OpenEnded.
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
 * Returns true iff the gap of a closed-ended vault satisfies
 * kMinInvestmentPeriod <= (red - sub) < kMaxInvestmentPeriod. Before
 * fixLendingProtocolV1_2 the lower bound is kLegacyMinInvestmentPeriod.
 *
 * The arithmetic is performed in std::int64_t so that @p sub near UINT32_MAX
 * does not overflow. Shared by VaultCreate::preflight and the ValidVault
 * invariant.
 *
 * @param rules The rules that select the lower bound.
 * @param sub The value of sfSubscriptionDate.
 * @param red The value of sfRedemptionDate.
 */
[[nodiscard]] bool
isValidClosedEndedGap(Rules const& rules, std::uint32_t sub, std::uint32_t red);

/**
 * Returns true iff a closed-ended vault with the given RedemptionDate may fund
 * a loan with the given schedule. Shared by LoanSet::preclaim and the
 * ValidLoan invariant.
 *
 * With fixLendingProtocolV1_2 the final grace period must end kLoanRedemptionBuffer
 * seconds before RedemptionDate: startDate + paymentInterval * paymentTotal +
 * gracePeriod + kLoanRedemptionBuffer <= redemptionDate.
 *
 * Before the fix the grace period is ignored and the final due date must
 * precede RedemptionDate by kLegacyLoanRedemptionBuffer seconds.
 *
 * @param rules The rules that select the bound.
 * @param startDate The value of sfStartDate.
 * @param paymentInterval The value of sfPaymentInterval.
 * @param paymentTotal The number of scheduled payments.
 * @param gracePeriod The value of sfGracePeriod.
 * @param redemptionDate The value of sfRedemptionDate.
 * @return true if the schedule, with the grace period under fixLendingProtocolV1_2, ends at
 *         least the required buffer before redemptionDate; false otherwise, including when the
 *         final due date is after redemptionDate.
 */
[[nodiscard]] bool
isValidClosedEndedLoanSchedule(
    Rules const& rules,
    std::uint32_t startDate,
    std::uint32_t paymentInterval,
    std::uint32_t paymentTotal,
    std::uint32_t gracePeriod,
    std::uint32_t redemptionDate);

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
