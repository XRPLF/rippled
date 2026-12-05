#include <xrpl/ledger/helpers/VaultHelpers.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/CredentialHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultManagerHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>  // IWYU pragma: keep
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace xrpl {

namespace {

[[nodiscard]] int
fixedBaseScale(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::fixedBaseScale : valid Vault sle");
    Asset const asset = vault->at(sfAsset);
    // sfScale is never written for an integral asset (VaultCreate only sets
    // it when scale != 0, and integral assets always get scale 0), so it
    // must not be read here; vaultBaseScale ignores the scale argument for
    // an integral asset anyway.
    if (asset.integral())
        return 0;
    return vaultBaseScale(asset, vault->at(sfScale));
}

// Thin, vault-specific wrapper over posteriorAssetScale: used by
// getPosteriorVaultScale and the cash outflow rounding below.
[[nodiscard]] int
posteriorScale(SLE::ConstRef vault, Number const& reference, Number const& delta)
{
    return detail::posteriorAssetScale(
        getVaultVersion(vault), vault->at(sfAsset), fixedBaseScale(vault), reference, delta);
}

// FixedPrecision-only counterpart to clampToAssetsTotalScale, for cash
// outflows (VaultWithdraw, VaultClawback): rounds the magnitude of delta
// toward zero at AssetsAvailable's own posterior scale, the balance the cash
// actually leaves, instead of the derived AssetsTotal cache. Same
// tecPRECISION_LOSS and integral-asset and magnitude-never-exceeds-delta
// rules as clampToAssetsTotalScale. Not part of the public interface; reached
// only through clampVaultOutflow.
//
// For an outflow it is safe to round the delta directly, unlike the credit
// case: amount on the posterior grid of AssetsAvailable always leaves
// AssetsAvailable minus amount representable, since the posterior grid is
// exactly the grid AssetsAvailable itself will canonicalize to after the
// subtraction.
[[nodiscard]] std::expected<STAmount, TER>
clampToAvailableScale(SLE::ConstRef vault, STAmount const& delta)
{
    XRPL_ASSERT(
        delta.asset() == vault->at(sfAsset),
        "xrpl::clampToAvailableScale : delta and vault asset match");
    XRPL_ASSERT(
        getVaultVersion(vault) == VaultVersion::FixedPrecision,
        "xrpl::clampToAvailableScale : FixedPrecision Vault");
    XRPL_ASSERT(delta.negative(), "xrpl::clampToAvailableScale : outflow delta is negative");

    Asset const asset = vault->at(sfAsset);
    STAmount magnitude = delta.negative() ? -delta : delta;
    if (asset.integral())
        return magnitude;

    STAmount const rounded = roundToScale(
        delta,
        posteriorScale(vault, vault->at(sfAssetsAvailable), delta),
        Number::RoundingMode::TowardsZero);
    STAmount actualDelta = rounded.negative() ? -rounded : rounded;

    XRPL_ASSERT(
        abs(actualDelta) <= abs(delta),
        "xrpl::clampToAvailableScale : actual delta smaller or equal to calculated delta");

    // Reject changes below scale precision (1 ULP) to prevent share balance changes
    // without corresponding asset movements.
    if (actualDelta <= beast::kZero)
        return std::unexpected(tecPRECISION_LOSS);

    return actualDelta;
}

[[nodiscard]] VaultKind
decodeVaultKind(std::optional<std::uint8_t> vaultKind)
{
    if (vaultKind && *vaultKind == std::to_underlying(VaultKind::ClosedEnded))
        return VaultKind::ClosedEnded;
    if (vaultKind && *vaultKind == std::to_underlying(VaultKind::Rolling))
        return VaultKind::Rolling;
    return VaultKind::OpenEnded;
}

// Write cached AssetsTotal from getAssetsTotal, as the exact total rounded
// Downward to the Vault asset's 16-digit STAmount representation. Below
// coarsening this equals the exact total; above it, the cache is a
// deliberate floor of the exact value. Internal to adjustVaultBalances,
// the only writer of AssetsAvailable, AssetsDeployed, AssetsTotal,
// YieldUnrealized and LossUnrealized on a FixedPrecision Vault after
// creation; not part of the public interface.
void
syncAssetsTotal(SLE::Ref vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::syncAssetsTotal : valid Vault sle");
    Asset const asset = vault->at(sfAsset);

    // adjustVaultBalances writes AssetsAvailable as an already-canonical
    // STAmount before calling this, so the associateAsset pass a transactor
    // runs afterwards is always a no-op. If this fires, AssetsAvailable was
    // written some other way.
    XRPL_ASSERT(
        (STAmount{asset, vault->at(sfAssetsAvailable)} == vault->at(sfAssetsAvailable)),
        "xrpl::syncAssetsTotal : AssetsAvailable is a 16-digit STAmount value");

    NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
    vault->at(sfAssetsTotal) = STAmount{asset, getAssetsTotal(vault)};
}

[[nodiscard]] bool
debitIsNonZeroDust(SLE::ConstRef vault, Number const& amount)
{
    if (amount == 0)
        return false;

    auto const total = getVaultVersion(vault) == VaultVersion::FixedPrecision
        ? vault->at(sfAssetsAvailable)
        : getAssetsTotal(vault);
    auto const asset = vault->at(sfAsset);
    return STAmount{asset, total - amount} == STAmount{asset, total};
}
}  // namespace

namespace detail {

[[nodiscard]] int
liveScale(Number const& reference, Asset const& asset, int baseScale)
{
    if (reference == beast::kZero)
        return baseScale;
    // Round Downward, not the ambient mode: the live exponent must match the
    // exponent syncAssetsTotal actually stores (also Downward), regardless of
    // what rounding mode the caller's own arithmetic is using.
    NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
    return std::max(baseScale, scale(reference, asset));
}

[[nodiscard]] int
posteriorAssetScale(
    VaultVersion version,
    Asset const& asset,
    int baseScale,
    Number const& reference,
    Number const& delta)
{
    // ToNearest for the sum and for scale()'s canonicalization of it, as the
    // Legacy/CashBasis clamp always did; liveScale sets its own mode.
    NumberRoundModeGuard const rg(Number::RoundingMode::ToNearest);
    Number const posterior = reference + delta;

    switch (version)
    {
        case VaultVersion::Legacy:
        case VaultVersion::CashBasis:
            return scale(posterior, asset);
        case VaultVersion::FixedPrecision:
            return liveScale(posterior, asset, baseScale);
    }
    // LCOV_EXCL_START
    UNREACHABLE("xrpl::detail::posteriorAssetScale : valid VaultVersion");
    return Number::kMinExponent - 1;
    // LCOV_EXCL_STOP
}

[[nodiscard]] STAmount
creditToPosteriorScale(
    Asset const& asset,
    Number const& reference,
    int baseScale,
    Number const& raw,
    Number::RoundingMode roundingMode)
{
    // Floor the SUM (reference + raw), not just raw. See
    // creditToPosteriorAvailableScale's doc: a delta floored on its own grid
    // can still leave a 17-digit sum once the reference has crossed a power
    // of ten.
    //
    // Both reference + raw and flooredSum - reference can carry more digits
    // than Number holds (the sum is on the posterior grid, the reference on
    // the finer one). Compute both under roundingMode, not the caller's
    // ambient mode, so the credit this returns never exceeds raw.
    //
    // Take the grid from this same sum. A sum just under a power of ten that
    // rounds up to it in another mode would pick the coarser grid, and
    // flooring the unrounded sum on it would land below reference.
    NumberRoundModeGuard const rg(roundingMode);
    Number const sum = reference + raw;
    int const atScale = liveScale(sum, asset, baseScale);
    Number const flooredSum = roundToAsset(asset, sum, atScale, roundingMode);
    STAmount const credit{asset, flooredSum - reference};
    XRPL_ASSERT_PARTS(
        roundingMode != Number::RoundingMode::Downward ||
            (credit >= beast::kZero && Number(credit) <= raw),
        "xrpl::detail::creditToPosteriorScale",
        "credit is between zero and raw");
    return credit;
}

[[nodiscard]] int
getPosteriorVaultScale(SLE::ConstRef vault, STAmount const& delta)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::detail::getPosteriorVaultScale : valid Vault sle");
    XRPL_ASSERT(
        delta.asset() == vault->at(sfAsset),
        "xrpl::detail::getPosteriorVaultScale : delta and Vault asset match");
    return posteriorScale(vault, getAssetsTotal(vault), delta);
}

}  // namespace detail

[[nodiscard]] Number
getAssetsTotal(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getAssetsTotal : valid Vault sle");

    if (getVaultVersion(vault) != VaultVersion::FixedPrecision)
        return vault->at(sfAssetsTotal);

    // AssetsAvailable is at -Scale (or coarser) and AssetsDeployed is always at
    // -Scale, so the sum is exact while it fits 19 digits. Fix the mode so a
    // sum that does not fit rounds the same way for every caller.
    NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
    return vault->at(sfAssetsAvailable) + vault->at(sfAssetsDeployed);
}

[[nodiscard]] Number
vaultAccruedInterest(ReadView const& view, SLE::ConstRef vault)
{
    Number const unearned = vault->at(sfUnearnedInterest);
    if (unearned <= Number{})
        return Number{};

    Number const rate = vault->at(sfAccrualRate);
    if (rate <= Number{})
        return Number{};

    // Round down: never recognize more than certainly earned, and land the
    // total on the grid sfAssetsTotal is stored on.
    NumberRoundModeGuard const guard(Number::RoundingMode::Downward);
    auto const now = view.parentCloseTime().time_since_epoch().count();
    Number const raw = rate * Number{now} - vault->at(sfAccrualAnchor);
    if (raw <= Number{})
        return Number{};
    Number const earned = raw >= unearned ? unearned : raw;
    Number const total = getAssetsTotal(vault);
    Number const posterior = STAmount{Asset{vault->at(sfAsset)}, total + earned};
    return posterior > total ? posterior - total : Number{};
}

namespace {

/* The vault's assets including interest earned since each loan last settled.
 *
 * sfAssetsTotal only holds interest that has been recognized, so between loan
 * events it lags by the amount accrued since then. Pricing adds
 * that back rather than writing it, which keeps sfAssetsTotal equal to the
 * vault's cash-plus-receivables and leaves the deposit/withdraw invariants
 * (which require sfAssetsTotal to move only with the vault balance) intact.
 *
 * Before featureLendingProtocolV1_1 the whole of a loan's interest is
 * recognized at origination, so the assets total stands alone.
 */
[[nodiscard]] Number
netAssetsTotal(ReadView const& view, SLE::ConstRef vault)
{
    Number const assetTotal = getAssetsTotal(vault);
    if (!view.rules().enabled(featureLendingProtocolV1_1))
        return assetTotal;

    // Positions are valued at read from the pseudo-account's holdings, never
    // folded into sfAssetsTotal.
    return assetTotal + vaultAccruedInterest(view, vault) + vaultPositionsValue(view, vault);
}

}  // namespace

Number
vaultNetAssetValue(ReadView const& view, SLE::ConstRef vault)
{
    return netAssetsTotal(view, vault) - vault->at(sfLossUnrealized);
}

[[nodiscard]] TER
adjustVaultBalances(SLE::Ref vault, VaultBalanceChange const& change, beast::Journal j)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT, "xrpl::adjustVaultBalances : valid Vault sle");
    XRPL_ASSERT(
        getVaultVersion(vault) == VaultVersion::FixedPrecision,
        "xrpl::adjustVaultBalances : FixedPrecision Vault");
    Asset const asset = vault->at(sfAsset);
    STAmount const cash = change.cash.value_or(STAmount{asset, 0});
    XRPL_ASSERT(cash.asset() == asset, "xrpl::adjustVaultBalances : cash and Vault asset match");
    // This is the mode the ledger's own transfers (trust line / MPT balance
    // updates) normalize in; computing AA' with any other ambient mode would
    // not reproduce what the real transfer just did to the backing balance.
    XRPL_ASSERT(
        Number::getround() == Number::RoundingMode::ToNearest,
        "xrpl::adjustVaultBalances : ambient rounding mode is ToNearest");

    // AA' is the exact trust-line/MPT arithmetic the ledger uses for the
    // transfer itself: a Number sum re-canonicalized to the asset's 16-digit
    // STAmount precision. MPT and XRP sums are already integral, so this is
    // a no-op rounding for them.
    //
    // AssetsDeployed, LossUnrealized and YieldUnrealized move no cash, so they stay
    // exact Number sums; the asserts below check each fits 16 digits, rather
    // than letting an STAmount conversion round it silently.
    STAmount const availableAfter{asset, Number(vault->at(sfAssetsAvailable)) + Number(cash)};
    Number const assetsDeployedAfter = Number(vault->at(sfAssetsDeployed)) + change.deployed;
    Number const lossUnrealizedAfter = Number(vault->at(sfLossUnrealized)) + change.loss;
    // LoanSet, LoanPay and default each move YieldUnrealized by the change in
    // the Loan's own TotalValueOutstanding - PrincipalOutstanding -
    // ManagementFeeOutstanding, so it always equals that sum over the
    // Vault's Loans and cannot go negative.
    Number const yieldUnrealizedAfter = Number(vault->at(sfYieldUnrealized)) + change.yield;

    if (availableAfter < beast::kZero || assetsDeployedAfter < beast::kZero ||
        lossUnrealizedAfter < beast::kZero || yieldUnrealizedAfter < beast::kZero)
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "adjustVaultBalances: a balance would become negative."
                        << " AssetsAvailable: " << Number(availableAfter)
                        << ", AssetsDeployed: " << assetsDeployedAfter
                        << ", LossUnrealized: " << lossUnrealizedAfter
                        << ", YieldUnrealized: " << yieldUnrealizedAfter;
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }

    // The impairment rule: a Loan can only be impaired for as much as it
    // still owes. Reachable only through LoanManage's impair.
    if (lossUnrealizedAfter > assetsDeployedAfter)
        return tecLIMIT_EXCEEDED;

    // Every caller derives principal from a Loan's own PrincipalOutstanding so the new total must
    // stay representable at the asset's own 16-digit precision too.
    XRPL_ASSERT(
        (STAmount{asset, assetsDeployedAfter} == assetsDeployedAfter),
        "xrpl::adjustVaultBalances : AssetsDeployed is a 16-digit STAmount value");
    XRPL_ASSERT(
        (STAmount{asset, lossUnrealizedAfter} == lossUnrealizedAfter),
        "xrpl::adjustVaultBalances : LossUnrealized is a 16-digit STAmount value");
    XRPL_ASSERT(
        (STAmount{asset, yieldUnrealizedAfter} == yieldUnrealizedAfter),
        "xrpl::adjustVaultBalances : YieldUnrealized is a 16-digit STAmount value");

    vault->at(sfAssetsAvailable) = availableAfter;
    vault->at(sfAssetsDeployed) = assetsDeployedAfter;
    vault->at(sfLossUnrealized) = lossUnrealizedAfter;
    vault->at(sfYieldUnrealized) = yieldUnrealizedAfter;
    syncAssetsTotal(vault);

    return tesSUCCESS;
}

[[nodiscard]] TER
adjustVaultCash(SLE::Ref vault, STAmount const& delta, beast::Journal j)
{
    if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
        return adjustVaultBalances(vault, {.cash = delta}, j);

    vault->at(sfAssetsTotal) += delta;
    vault->at(sfAssetsAvailable) += delta;
    return tesSUCCESS;
}

[[nodiscard]] int
getVaultScale(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultScale : valid Vault sle");

    Number const assetsTotal = getAssetsTotal(vault);
    switch (getVaultVersion(vault))
    {
        case VaultVersion::Legacy:
        case VaultVersion::CashBasis:
            return scale(assetsTotal, vault->at(sfAsset));
        case VaultVersion::FixedPrecision:
            return detail::liveScale(assetsTotal, vault->at(sfAsset), fixedBaseScale(vault));
    }
    // LCOV_EXCL_START
    UNREACHABLE("xrpl::getVaultScale : valid VaultVersion");
    return Number::kMinExponent - 1;
    // LCOV_EXCL_STOP
}

[[nodiscard]] int
getVaultBaseScale(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultBaseScale : valid Vault sle");

    switch (getVaultVersion(vault))
    {
        case VaultVersion::Legacy:
        case VaultVersion::CashBasis:
            return getVaultScale(vault);
        case VaultVersion::FixedPrecision:
            return fixedBaseScale(vault);
    }
    // LCOV_EXCL_START
    UNREACHABLE("xrpl::getVaultBaseScale : valid VaultVersion");
    return Number::kMinExponent - 1;
    // LCOV_EXCL_STOP
}

[[nodiscard]] STAmount
roundToPosteriorVaultScale(
    SLE::ConstRef vault,
    STAmount const& amount,
    Number::RoundingMode roundingMode)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT, "xrpl::roundToPosteriorVaultScale : valid Vault sle");
    XRPL_ASSERT(
        amount.asset() == vault->at(sfAsset),
        "xrpl::roundToPosteriorVaultScale : amount and Vault asset match");
    if (amount.integral())
        return amount;
    return roundToScale(amount, detail::getPosteriorVaultScale(vault, amount), roundingMode);
}

[[nodiscard]] STAmount
creditToPosteriorAvailableScale(
    SLE::ConstRef vault,
    Number const& raw,
    Number::RoundingMode roundingMode)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::creditToPosteriorAvailableScale : valid Vault sle");
    Asset const asset = vault->at(sfAsset);
    if (asset.integral())
    {
        NumberRoundModeGuard const rg(roundingMode);
        return STAmount{asset, raw};
    }

    Number const reference = vault->at(sfAssetsAvailable);
    return detail::creditToPosteriorScale(
        asset, reference, fixedBaseScale(vault), raw, roundingMode);
}

[[nodiscard]] Number
getVaultOpenLimit(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultOpenLimit : valid Vault sle");
    XRPL_ASSERT(
        getVaultVersion(vault) == VaultVersion::FixedPrecision,
        "xrpl::getVaultOpenLimit : FixedPrecision Vault");
    return Number{9, 15 + getVaultBaseScale(vault)};
}

[[nodiscard]] TER
checkOptionalVaultInflow(SLE::ConstRef vault, STAmount const& amount)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT, "xrpl::checkOptionalVaultInflow : valid Vault sle");
    XRPL_ASSERT(
        amount.asset() == vault->at(sfAsset),
        "xrpl::checkOptionalVaultInflow : amount and Vault asset match");
    XRPL_ASSERT(!amount.negative(), "xrpl::checkOptionalVaultInflow : non-negative amount");
    if (amount.negative())
        return tefINTERNAL;  // LCOV_EXCL_LINE
    if (getVaultVersion(vault) != VaultVersion::FixedPrecision)
        return tesSUCCESS;

    STAmount const rounded =
        roundToPosteriorVaultScale(vault, amount, Number::RoundingMode::TowardsZero);
    int const baseScale = getVaultBaseScale(vault);
    // Keep this explicit even though a non-negative YieldUnrealized makes the
    // Open-zone capacity ceiling reject every coarsening transition too. The
    // protocol defines both conditions independently.
    if (detail::getPosteriorVaultScale(vault, rounded) != baseScale)
        return tecLIMIT_EXCEEDED;

    if (vaultOpenZoneCapacity(vault, rounded) > getVaultOpenLimit(vault))
        return tecLIMIT_EXCEEDED;
    return tesSUCCESS;
}

[[nodiscard]] Number
vaultOpenZoneCapacity(SLE::ConstRef vault, Number const& roundedAmount)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT, "xrpl::vaultOpenZoneCapacity : valid Vault sle");
    XRPL_ASSERT(
        getVaultVersion(vault) == VaultVersion::FixedPrecision,
        "xrpl::vaultOpenZoneCapacity : FixedPrecision Vault");
    NumberRoundModeGuard const rg(Number::RoundingMode::TowardsZero);
    return getAssetsTotal(vault) + vault->at(sfYieldUnrealized) + roundedAmount;
}

[[nodiscard]] TER
checkDebitNotDust(
    SLE::ConstRef vault,
    Number const& amount,
    beast::Journal j,
    std::string_view name)
{
    try
    {
        if (debitIsNonZeroDust(vault, amount))
        {
            JLOG(j.debug()) << name << ": amount too small to change stored vault balance";
            return tecPRECISION_LOSS;
        }
    }
    // LCOV_EXCL_START
    catch (std::overflow_error const&)
    {
        // It's easy to hit this exception from Number with large enough Scale
        // so we avoid spamming the log and only use debug here.
        JLOG(j.debug())  //
            << name << ": overflow error with"
            << " scale=" << (int)vault->at(sfScale)  //
            << ", assetsTotal=" << vault->at(sfAssetsTotal) << ", amount=" << amount;
        return tecPATH_DRY;
    }
    // LCOV_EXCL_STOP
    return tesSUCCESS;
}

[[nodiscard]] std::optional<STAmount>
assetsToSharesDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    Number const& classTotal)
{
    XRPL_ASSERT(!assets.negative(), "xrpl::assetsToSharesDeposit : non-negative assets");
    XRPL_ASSERT(
        assets.asset() == vault->at(sfAsset),
        "xrpl::assetsToSharesDeposit : assets and vault match");
    if (assets.negative() || assets.asset() != vault->at(sfAsset))
        return std::nullopt;  // LCOV_EXCL_LINE

    STAmount shares{MPTIssue{makeMptID(issuance->at(sfSequence), issuance->at(sfIssuer))}};
    if (classTotal <= Number{})
    {
        return STAmount{
            shares.asset(),
            Number(assets.mantissa(), assets.exponent() + vault->at(sfScale)).truncate()};
    }

    Number const shareTotal = issuance->at(sfOutstandingAmount);
    shares = ((shareTotal * assets) / classTotal).truncate();
    return shares;
}

[[nodiscard]] std::optional<STAmount>
assetsToSharesDeposit(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets)
{
    XRPL_ASSERT(!assets.negative(), "xrpl::assetsToSharesDeposit : non-negative assets");
    XRPL_ASSERT(
        assets.asset() == vault->at(sfAsset),
        "xrpl::assetsToSharesDeposit : assets and vault match");
    if (assets.negative() || assets.asset() != vault->at(sfAsset))
        return std::nullopt;  // LCOV_EXCL_LINE

    // Inside a struck window every deal converts at the one price.
    if (auto const struck = struckPriceInForce(view, vault, DealSide::Deposit))
        return STAmount{vault->at(sfShareMPTID), (Number{assets} / *struck).truncate()};

    return assetsToSharesDeposit(vault, issuance, assets, netAssetsTotal(view, vault));
}

[[nodiscard]] std::optional<STAmount>
sharesToAssetsDeposit(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Number const& classTotal)
{
    XRPL_ASSERT(!shares.negative(), "xrpl::sharesToAssetsDeposit : non-negative shares");
    MPTIssue const share{makeMptID(issuance->at(sfSequence), issuance->at(sfIssuer))};
    XRPL_ASSERT(shares.asset() == share, "xrpl::sharesToAssetsDeposit : shares and issuance match");
    if (shares.negative() || shares.asset() != share)
        return std::nullopt;  // LCOV_EXCL_LINE

    STAmount assets{vault->at(sfAsset)};
    if (classTotal <= Number{})
    {
        return STAmount{
            assets.asset(), shares.mantissa(), shares.exponent() - vault->at(sfScale), false};
    }

    Number const shareTotal = issuance->at(sfOutstandingAmount);
    assets = (classTotal * shares) / shareTotal;
    return assets;
}

[[nodiscard]] std::optional<STAmount>
sharesToAssetsDeposit(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares)
{
    XRPL_ASSERT(!shares.negative(), "xrpl::sharesToAssetsDeposit : non-negative shares");
    MPTIssue const share{makeMptID(issuance->at(sfSequence), issuance->at(sfIssuer))};
    XRPL_ASSERT(shares.asset() == share, "xrpl::sharesToAssetsDeposit : shares and issuance match");
    if (shares.negative() || shares.asset() != share)
        return std::nullopt;  // LCOV_EXCL_LINE

    if (auto const struck = struckPriceInForce(view, vault, DealSide::Deposit))
        return STAmount{vault->at(sfAsset), Number{shares} * *struck};

    return sharesToAssetsDeposit(vault, issuance, shares, netAssetsTotal(view, vault));
}

[[nodiscard]] std::expected<STAmount, TER>
clampToAssetsTotalScale(SLE::ConstRef vault, STAmount const& delta)
{
    XRPL_ASSERT(
        delta.asset() == vault->at(sfAsset),
        "xrpl::clampToAssetsTotalScale : delta and vault asset match");

    Asset const asset = vault->at(sfAsset);

    STAmount magnitude = delta.negative() ? -delta : delta;
    if (asset.integral())
    {
        return magnitude;
    }

    STAmount actualDelta;
    if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
    {
        // FixedPrecision only reaches this branch for credits (VaultDeposit);
        // outflows go through clampVaultOutflow -> clampToAvailableScale,
        // which rounds at AssetsAvailable's own posterior scale instead.
        XRPL_ASSERT(
            !delta.negative(), "xrpl::clampToAssetsTotalScale : FixedPrecision credit only");
        STAmount const rounded =
            roundToPosteriorVaultScale(vault, delta, Number::RoundingMode::TowardsZero);
        actualDelta = rounded.negative() ? -rounded : rounded;
    }
    else
    {
        Number const assetsTotal = getAssetsTotal(vault);

        // Calculate the scale after applying the delta using ToNearest rounding.
        // This aligns the delta with scale checks used by vault invariants.
        int const postScale = [&] {
            NumberRoundModeGuard const rg(Number::RoundingMode::ToNearest);
            return scale(assetsTotal + delta, asset);
        }();

        if (delta.negative())
        {
            // For withdrawals (debits), floor the magnitude to the target scale
            // to ensure exact grid alignment without paying out extra assets.
            actualDelta = roundToScale(magnitude, postScale, Number::RoundingMode::Downward);
        }
        else
        {
            // For deposits (credits), derive actualDelta from the floored posterior total.
            // This prevents grid alignment issues from crediting the vault more than deposited.
            //
            // Sum using Downward rounding so intermediate precision doesn't round up
            // and exceed the original requested amount.
            Number const posterior = [&] {
                NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
                return assetsTotal + magnitude;
            }();

            Number const roundedPosterior =
                roundToAsset(asset, posterior, postScale, Number::RoundingMode::Downward);
            actualDelta = STAmount{asset, roundedPosterior - assetsTotal};
        }
    }

    XRPL_ASSERT(
        abs(actualDelta) <= abs(delta),
        "xrpl::clampToAssetsTotalScale : actual delta smaller or equal to calculated delta");

    // Reject changes below scale precision (1 ULP) to prevent share balance changes
    // without corresponding asset movements.
    if (actualDelta <= beast::kZero)
        return std::unexpected(tecPRECISION_LOSS);

    return actualDelta;
}

[[nodiscard]] std::expected<STAmount, TER>
clampVaultOutflow(SLE::ConstRef vault, STAmount const& delta)
{
    XRPL_ASSERT(delta.negative(), "xrpl::clampVaultOutflow : outflow delta is negative");
    return getVaultVersion(vault) == VaultVersion::FixedPrecision
        ? clampToAvailableScale(vault, delta)
        : clampToAssetsTotalScale(vault, delta);
}

[[nodiscard]] int
vaultBaseScale(Asset const& asset, std::uint8_t scale)
{
    if (asset.integral())
        return 0;
    return -static_cast<int>(scale);
}

[[nodiscard]] bool
isOnVaultBaseGrid(Asset const& asset, Number const& value, int baseScale)
{
    // isRepresentable first: building an STAmount from an out-of-range value
    // throws, and this checks user-supplied values in preclaim.
    return isRepresentable(asset, value) && STAmount{asset, value} == value &&
        roundToAsset(asset, value, baseScale, Number::RoundingMode::TowardsZero) == value;
}

[[nodiscard]] TER
checkAssetsMaximum(SLE::ConstRef vault, Number const& amount)
{
    return isOnVaultBaseGrid(vault->at(sfAsset), amount, getVaultBaseScale(vault))
        ? TER{tesSUCCESS}
        : TER{tecPRECISION_LOSS};
}

[[nodiscard]] Number
assetsTotalForWithdrawal(ReadView const& view, SLE::ConstRef vault, WaiveUnrealizedLoss waive)
{
    Number assetTotal = netAssetsTotal(view, vault);
    if (waive == WaiveUnrealizedLoss::No)
        assetTotal -= vault->at(sfLossUnrealized);
    return assetTotal;
}

[[nodiscard]] std::optional<STAmount>
assetsToSharesWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    TruncateShares truncate,
    Number const& classTotal)
{
    XRPL_ASSERT(!assets.negative(), "xrpl::assetsToSharesWithdraw : non-negative assets");
    XRPL_ASSERT(
        assets.asset() == vault->at(sfAsset),
        "xrpl::assetsToSharesWithdraw : assets and vault match");
    if (assets.negative() || assets.asset() != vault->at(sfAsset))
        return std::nullopt;  // LCOV_EXCL_LINE

    STAmount shares{MPTIssue{makeMptID(issuance->at(sfSequence), issuance->at(sfIssuer))}};
    if (classTotal <= Number{})
        return shares;
    Number const shareTotal = issuance->at(sfOutstandingAmount);
    Number result = (shareTotal * assets) / classTotal;
    if (truncate == TruncateShares::Yes)
        result = result.truncate();
    shares = result;
    return shares;
}

[[nodiscard]] std::optional<STAmount>
assetsToSharesWithdraw(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& assets,
    TruncateShares truncate,
    WaiveUnrealizedLoss waive)
{
    XRPL_ASSERT(!assets.negative(), "xrpl::assetsToSharesWithdraw : non-negative assets");
    XRPL_ASSERT(
        assets.asset() == vault->at(sfAsset),
        "xrpl::assetsToSharesWithdraw : assets and vault match");
    if (assets.negative() || assets.asset() != vault->at(sfAsset))
        return std::nullopt;  // LCOV_EXCL_LINE

    // A waived withdrawal is valued at the full assets total, which the struck
    // price, net of the unrealized loss, does not carry.
    if (auto const struck = waive == WaiveUnrealizedLoss::No
            ? struckPriceInForce(view, vault, DealSide::Withdrawal)
            : std::nullopt)
    {
        Number struckShares = Number{assets} / *struck;
        if (truncate == TruncateShares::Yes)
            struckShares = struckShares.truncate();
        return STAmount{vault->at(sfShareMPTID), struckShares};
    }

    return assetsToSharesWithdraw(
        vault, issuance, assets, truncate, assetsTotalForWithdrawal(view, vault, waive));
}

[[nodiscard]] std::optional<STAmount>
sharesToAssetsWithdraw(
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    Number const& classTotal)
{
    XRPL_ASSERT(!shares.negative(), "xrpl::sharesToAssetsWithdraw : non-negative shares");
    MPTIssue const share{makeMptID(issuance->at(sfSequence), issuance->at(sfIssuer))};
    XRPL_ASSERT(
        shares.asset() == share, "xrpl::sharesToAssetsWithdraw : shares and issuance match");
    if (shares.negative() || shares.asset() != share)
        return std::nullopt;  // LCOV_EXCL_LINE

    STAmount assets{vault->at(sfAsset)};
    if (classTotal <= Number{})
        return assets;
    Number const shareTotal = issuance->at(sfOutstandingAmount);
    assets = (classTotal * shares) / shareTotal;
    return assets;
}

[[nodiscard]] std::optional<STAmount>
sharesToAssetsWithdraw(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef issuance,
    STAmount const& shares,
    WaiveUnrealizedLoss waive)
{
    XRPL_ASSERT(!shares.negative(), "xrpl::sharesToAssetsWithdraw : non-negative shares");
    XRPL_ASSERT(
        shares.asset() == vault->at(sfShareMPTID),
        "xrpl::sharesToAssetsWithdraw : shares and vault match");
    if (shares.negative() || shares.asset() != vault->at(sfShareMPTID))
        return std::nullopt;  // LCOV_EXCL_LINE

    // A waived withdrawal is valued at the full assets total, which the struck
    // price, net of the unrealized loss, does not carry.
    if (auto const struck = waive == WaiveUnrealizedLoss::No
            ? struckPriceInForce(view, vault, DealSide::Withdrawal)
            : std::nullopt)
        return STAmount{vault->at(sfAsset), Number{shares} * *struck};

    return sharesToAssetsWithdraw(
        vault, issuance, shares, assetsTotalForWithdrawal(view, vault, waive));
}

[[nodiscard]] bool
isSoleShareholder(ReadView const& view, AccountID const& account, SLE::ConstRef issuance)
{
    XRPL_ASSERT(
        issuance && issuance->getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::isSoleShareholder : valid issuance SLE");

    std::uint64_t const outstanding = issuance->at(sfOutstandingAmount);
    if (outstanding == 0)
        return false;

    auto const shareMPTID =
        makeMptID(issuance->getFieldU32(sfSequence), issuance->getAccountID(sfIssuer));
    auto const sleToken = view.read(keylet::mptoken(shareMPTID, account));
    if (!sleToken)
        return false;  // LCOV_EXCL_LINE

    return sleToken->getFieldU64(sfMPTAmount) == outstanding;
}

[[nodiscard]] VaultVersion
decodeVaultVersion(std::optional<std::uint8_t> leVersion)
{
    if (!leVersion)
        return VaultVersion::Legacy;
    if (*leVersion > std::to_underlying(VaultVersion::FixedPrecision))
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::decodeVaultVersion : invalid vault version");
        return VaultVersion::Legacy;
        // LCOV_EXCL_STOP
    }
    return static_cast<VaultVersion>(*leVersion);
}

[[nodiscard]] VaultVersion
getVaultVersion(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultVersion : valid Vault sle");
    return decodeVaultVersion(vault->at(~sfLEVersion));
}

[[nodiscard]] VaultVersion
getVaultDefaultVersion(Rules const& rules)
{
    // FixedPrecision requires featureLendingProtocolV1_1 (closed-ended Vaults and
    // cash-basis accounting) and fixCleanup3_4_0, so a FixedPrecision Vault always
    // sees both enabled. fixCleanup3_2_0 is already enabled on the network.
    if (rules.enabled(featureLendingProtocolV1_1) && rules.enabled(featureLendingProtocolV1_2) &&
        rules.enabled(fixCleanup3_4_0))
        return VaultVersion::FixedPrecision;
    if (rules.enabled(featureLendingProtocolV1_1))
        return VaultVersion::CashBasis;
    return VaultVersion::Legacy;
}

namespace {

/**
 * Seconds from the first window's open to this close time, or nullopt when the
 * vault is not rolling or the first window has not opened yet.
 */
[[nodiscard]] std::optional<std::uint64_t>
sinceFirstWindow(ReadView const& view, SLE::ConstRef vault)
{
    if (decodeVaultKind(vault->at(~sfVaultKind)) != VaultKind::Rolling)
        return std::nullopt;

    auto const start = vault->at(~sfSubscriptionDate);
    auto const interval = vault->at(~sfDealingInterval);
    if (!start || !interval || *interval == 0)
        return std::nullopt;

    auto const now = view.header().parentCloseTime.time_since_epoch().count();
    if (now < *start)
        return std::nullopt;

    return static_cast<std::uint64_t>(now) - static_cast<std::uint64_t>(*start);
}

}  // namespace

[[nodiscard]] bool
inDealingWindow(ReadView const& view, SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::inDealingWindow : valid Vault sle");

    if (decodeVaultKind(vault->at(~sfVaultKind)) != VaultKind::Rolling)
        return true;

    auto const elapsed = sinceFirstWindow(view, vault);
    if (!elapsed)
        return false;

    return *elapsed % vault->at(sfDealingInterval) < vault->at(sfDealingWindow);
}

[[nodiscard]] std::uint32_t
dealingWindowEnd(ReadView const& view, SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::dealingWindowEnd : valid Vault sle");

    auto const elapsed = sinceFirstWindow(view, vault);
    if (!elapsed)
        return 0;

    std::uint64_t const interval = vault->at(sfDealingInterval);
    std::uint64_t const opened = *elapsed - (*elapsed % interval);
    return static_cast<std::uint32_t>(
        vault->at(sfSubscriptionDate) + opened + vault->at(sfDealingWindow));
}

[[nodiscard]] std::uint8_t
getAccountingMethod(SLE::ConstRef vault)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT, "xrpl::getAccountingMethod : valid Vault sle");

    // sfAccountingMethod is SoeDefault, so presence, not its optional proxy,
    // tells a stamped method from an absent one.
    if (vault->isFieldPresent(sfAccountingMethod))
        return vault->at(sfAccountingMethod);

    return getVaultVersion(vault) >= VaultVersion::CashBasis ? kVaultAccountingCash
                                                             : kVaultAccountingLegacy;
}

[[nodiscard]] std::optional<Number>
struckPriceInForce(ReadView const& view, SLE::ConstRef vault, DealSide side)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::struckPriceInForce : valid Vault sle");

    if (decodeVaultKind(vault->at(~sfVaultKind)) != VaultKind::Rolling)
        return std::nullopt;
    if (!inDealingWindow(view, vault))
        return std::nullopt;

    // A stamp from an earlier window does not govern this one.
    if (vault->at(sfStruckUntil) != dealingWindowEnd(view, vault))
        return std::nullopt;

    Number const price =
        side == DealSide::Deposit ? vault->at(sfStruckDepositPrice) : vault->at(sfStruckPrice);
    if (price <= Number{})
        return std::nullopt;

    return price;
}

namespace {

/**
 * Write both struck prices from the vault's state at this ledger: deposits at
 * the assets total, as the deposit path outside a struck window prices them, and withdrawals
 * net of the unrealized loss. A withdrawal price with nothing left to back it
 * is written as zero, which leaves withdrawals to the path outside a struck window.
 */
void
setStruckPrices(ReadView const& view, SLE::Ref vault, Number const& shareTotal)
{
    Number const assetTotal = netAssetsTotal(view, vault);
    Number const netTotal = assetTotal - vault->at(sfLossUnrealized);
    vault->at(sfStruckDepositPrice) = assetTotal / shareTotal;
    vault->at(sfStruckPrice) = netTotal > Number{} ? netTotal / shareTotal : Number{};
}

}  // namespace

void
refreshStruckPrice(ApplyView& view, SLE::Ref vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::refreshStruckPrice : valid Vault sle");

    if (decodeVaultKind(vault->at(~sfVaultKind)) != VaultKind::Rolling)
        return;
    if (!inDealingWindow(view, vault) || vault->at(sfStruckUntil) != dealingWindowEnd(view, vault))
        return;

    auto const issuance = view.read(keylet::mptokenIssuance(vault->at(sfShareMPTID)));
    if (!issuance)
        return;  // LCOV_EXCL_LINE
    Number const shareTotal = issuance->at(sfOutstandingAmount);
    if (shareTotal <= Number{})
        return;

    setStruckPrices(view, vault, shareTotal);
    view.update(vault);
}

void
strikeWindowPrice(ApplyView& view, SLE::Ref vault, SLE::ConstRef issuance)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::strikeWindowPrice : valid Vault sle");

    if (decodeVaultKind(vault->at(~sfVaultKind)) != VaultKind::Rolling)
        return;
    if (!inDealingWindow(view, vault))
        return;

    auto const windowEnd = dealingWindowEnd(view, vault);
    if (vault->at(sfStruckUntil) == windowEnd)
        return;  // already struck for this window

    Number const shareTotal = issuance->at(sfOutstandingAmount);
    if (shareTotal <= Number{})
        return;  // no shares yet, so nothing to price against

    Number const assetTotal = netAssetsTotal(view, vault) - vault->at(sfLossUnrealized);
    if (assetTotal <= Number{})
        return;

    setStruckPrices(view, vault, shareTotal);
    vault->at(sfStruckUntil) = windowEnd;
    view.update(vault);
}

[[nodiscard]] bool
isAccrualAvailable(Rules const& rules)
{
    return rules.enabled(featureVaultContinuousAccrual) && rules.enabled(fixCleanup3_4_0) &&
        getVaultDefaultVersion(rules) == VaultVersion::CashBasis;
}

[[nodiscard]] VaultKind
getVaultKind(SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultKind : valid Vault sle");
    return decodeVaultKind(vault->at(~sfVaultKind));
}

[[nodiscard]] VaultKind
getVaultKind(STTx const& tx)
{
    return decodeVaultKind(tx[~sfVaultKind]);
}

[[nodiscard]] bool
isValidVaultKind(STTx const& tx)
{
    auto const kindField = tx[~sfVaultKind];
    if (!kindField)
        return true;
    return *kindField == std::to_underlying(VaultKind::OpenEnded) ||
        *kindField == std::to_underlying(VaultKind::ClosedEnded) ||
        *kindField == std::to_underlying(VaultKind::Rolling);
}

[[nodiscard]] bool
isValidClosedEndedGap(std::uint32_t sub, std::uint32_t red)
{
    auto const s = static_cast<std::int64_t>(sub);
    auto const r = static_cast<std::int64_t>(red);
    return r >= s + kMinInvestmentPeriod && r < s + kMaxInvestmentPeriod;
}

[[nodiscard]] VaultPhase
getVaultPhase(ReadView const& view, SLE::ConstRef vault)
{
    XRPL_ASSERT(vault && vault->getType() == ltVAULT, "xrpl::getVaultPhase : valid Vault sle");
    return getVaultPhase(
        view, (*vault)[~sfVaultKind], (*vault)[~sfSubscriptionDate], (*vault)[~sfRedemptionDate]);
}

[[nodiscard]] VaultPhase
getVaultPhase(
    ReadView const& view,
    std::optional<std::uint8_t> vaultKind,
    std::optional<std::uint32_t> subscriptionDate,
    std::optional<std::uint32_t> redemptionDate)
{
    if (!vaultKind || *vaultKind != std::to_underlying(VaultKind::ClosedEnded))
        return VaultPhase::NoPhase;

    // Subscription includes now == SubscriptionDate; Investment starts
    // strictly after SubscriptionDate.
    if (!hasExpired(view, subscriptionDate, ExpiryComparison::Exclusive))
        return VaultPhase::Subscription;
    if (!hasExpired(view, redemptionDate))
        return VaultPhase::Investment;
    return VaultPhase::Redemption;
}

[[nodiscard]] TER
checkVaultDomain(
    ReadView const& view,
    SLE::ConstRef issuance,
    AccountID const& subject,
    SuppressExpired suppressExpired)
{
    XRPL_ASSERT(
        issuance && issuance->getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::checkVaultDomain : valid issuance SLE");

    auto const maybeDomainID = issuance->at(~sfDomainID);
    if (!maybeDomainID)
        return tecNO_AUTH;

    auto const err = credentials::validDomain(view, *maybeDomainID, subject);
    if (err == tecEXPIRED && suppressExpired == SuppressExpired::Yes)
        return tesSUCCESS;

    return err;
}

[[nodiscard]] std::optional<VaultClass>
vaultClassOf(SLE::ConstRef vault, MPTID const& share)
{
    if (share == vault->at(sfShareMPTID))
        return VaultClass{.share = share, .tranche = std::nullopt};
    if (!vault->isFieldPresent(sfTranches))
        return std::nullopt;
    auto const& tranches = vault->getFieldArray(sfTranches);
    for (std::size_t i = 0; i < tranches.size(); ++i)
    {
        if (tranches[i][sfShareMPTID] == share)
            return VaultClass{.share = share, .tranche = i};
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<VaultClass>
vaultClassForTx(SLE::ConstRef vault, STTx const& tx)
{
    std::optional<VaultClass> fromAmount;
    if (auto const amount = tx[~sfAmount]; amount && amount->holds<MPTIssue>())
        fromAmount = vaultClassOf(vault, amount->get<MPTIssue>().getMptID());

    if (auto const share = tx[~sfShareMPTID])
    {
        auto const named = vaultClassOf(vault, *share);
        if (!named || (fromAmount && fromAmount->share != named->share))
            return std::nullopt;
        return named;
    }
    if (fromAmount)
        return fromAmount;
    return VaultClass{.share = vault->at(sfShareMPTID), .tranche = std::nullopt};
}

[[nodiscard]] Number
trancheClaim(STObject const& tranche, std::uint32_t accrualTime, NetClock::time_point now)
{
    Number const principal = tranche[sfPrincipalOutstanding];
    Number claim = principal + tranche[sfInterestAccrued];
    auto const elapsed = now.time_since_epoch().count();
    if (elapsed > accrualTime)
    {
        TenthBips32 const rate{tranche[sfInterestRate]};
        claim += tenthBipsOfValue(principal * Number(elapsed - accrualTime), rate) / kSecondsInYear;
    }
    return claim;
}

[[nodiscard]] std::vector<Number>
vaultClassValues(SLE::ConstRef vault, NetClock::time_point now, Number const& gross)
{
    std::vector<Number> values;
    Number remaining = gross > beast::kZero ? gross : Number{};
    if (vault->isFieldPresent(sfTranches))
    {
        std::uint32_t const accrualTime = (*vault)[~sfTrancheAccrualTime].value_or(0);
        for (auto const& tranche : vault->getFieldArray(sfTranches))
        {
            Number const value = std::min(trancheClaim(tranche, accrualTime, now), remaining);
            values.push_back(value);
            remaining -= value;
        }
    }
    values.push_back(remaining);
    return values;
}

[[nodiscard]] Number
vaultClassValue(
    SLE::ConstRef vault,
    VaultClass const& vaultClass,
    NetClock::time_point now,
    Number const& gross)
{
    auto const values = vaultClassValues(vault, now, gross);
    return vaultClass.tranche ? values[*vaultClass.tranche] : values.back();
}

void
settleTranches(SLE::Ref vault, NetClock::time_point now)
{
    if (!vault->isFieldPresent(sfTranches))
        return;
    SLE const& readable = *vault;
    std::uint32_t const accrualTime = readable[~sfTrancheAccrualTime].value_or(0);
    auto tranches = vault->getFieldArray(sfTranches);
    for (auto& tranche : tranches)
    {
        tranche[sfInterestAccrued] =
            trancheClaim(tranche, accrualTime, now) - tranche[sfPrincipalOutstanding];
    }
    vault->setFieldArray(sfTranches, tranches);
    auto const nowSeconds = static_cast<std::uint32_t>(now.time_since_epoch().count());
    vault->at(~sfTrancheAccrualTime) = std::max(accrualTime, nowSeconds);
}

[[nodiscard]] std::vector<Number>
trancheMargins(SLE::ConstRef vault, NetClock::time_point now)
{
    std::vector<Number> margins;
    if (!vault->isFieldPresent(sfTranches))
        return margins;
    Number const gross = getAssetsTotal(vault) - vault->at(sfLossUnrealized);
    std::uint32_t const accrualTime = (*vault)[~sfTrancheAccrualTime].value_or(0);
    Number claims;
    for (auto const& tranche : vault->getFieldArray(sfTranches))
    {
        claims += trancheClaim(tranche, accrualTime, now);
        TenthBips32 const allowed{kTenthBipsPerUnity.value() - tranche[sfSubordinationMinimum]};
        margins.push_back(tenthBipsOfValue(gross, allowed) - claims);
    }
    return margins;
}

[[nodiscard]] bool
trancheCoverageBreached(
    SLE::ConstRef vault,
    std::vector<Number> const& before,
    NetClock::time_point now)
{
    if (getAssetsTotal(vault) <= vault->at(sfAssetsAvailable))
        return false;
    auto const after = trancheMargins(vault, now);
    for (std::size_t i = 0; i < after.size() && i < before.size(); ++i)
    {
        if (after[i] < beast::kZero && after[i] < before[i])
            return true;
    }
    return false;
}

void
addTranchePrincipal(SLE::Ref vault, std::size_t index, Number const& delta)
{
    auto tranches = vault->getFieldArray(sfTranches);
    auto& tranche = tranches[index];
    tranche[sfPrincipalOutstanding] = tranche[sfPrincipalOutstanding] + delta;
    vault->setFieldArray(sfTranches, tranches);
}

void
reduceTrancheClaim(
    SLE::Ref vault,
    std::size_t index,
    Number const& redeemed,
    Number const& outstanding)
{
    auto tranches = vault->getFieldArray(sfTranches);
    auto& tranche = tranches[index];
    if (redeemed >= outstanding)
    {
        tranche[sfPrincipalOutstanding] = Number{};
        tranche[sfInterestAccrued] = Number{};
    }
    else
    {
        Number const principal = tranche[sfPrincipalOutstanding];
        Number const accrued = tranche[sfInterestAccrued];
        tranche[sfPrincipalOutstanding] = principal - principal * redeemed / outstanding;
        tranche[sfInterestAccrued] = accrued - accrued * redeemed / outstanding;
    }
    vault->setFieldArray(sfTranches, tranches);
}

[[nodiscard]] Number
classTotalForWithdrawal(
    ReadView const& view,
    SLE::ConstRef vault,
    VaultClass const& vaultClass,
    NetClock::time_point now,
    WaiveUnrealizedLoss waive)
{
    Number const gross = assetsTotalForWithdrawal(view, vault, waive);
    if (!vault->isFieldPresent(sfTranches))
        return gross;
    return vaultClassValue(vault, vaultClass, now, gross);
}

[[nodiscard]] bool
isSoleHolderOfVault(ReadView const& view, AccountID const& account, SLE::ConstRef vault)
{
    std::vector<MPTID> classes{vault->at(sfShareMPTID)};
    if (vault->isFieldPresent(sfTranches))
    {
        for (auto const& tranche : vault->getFieldArray(sfTranches))
            classes.push_back(tranche[sfShareMPTID]);
    }
    bool holdsAny = false;
    for (auto const& share : classes)
    {
        auto const issuance = view.read(keylet::mptokenIssuance(share));
        if (!issuance || issuance->at(sfOutstandingAmount) == 0)
            continue;
        if (!isSoleShareholder(view, account, issuance))
            return false;
        holdsAny = true;
    }
    return holdsAny;
}

[[nodiscard]] bool
isOnlyClassOutstanding(ReadView const& view, SLE::ConstRef vault, MPTID const& share)
{
    std::vector<MPTID> classes{vault->at(sfShareMPTID)};
    if (vault->isFieldPresent(sfTranches))
    {
        for (auto const& tranche : vault->getFieldArray(sfTranches))
            classes.push_back(tranche[sfShareMPTID]);
    }
    return std::ranges::none_of(classes, [&view, &share](MPTID const& other) {
        if (other == share)
            return false;
        auto const issuance = view.read(keylet::mptokenIssuance(other));
        return issuance && issuance->at(sfOutstandingAmount) != 0;
    });
}

}  // namespace xrpl
