#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/Units.h>

#include <boost/multiprecision/cpp_int.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace xrpl {

[[nodiscard]] TER
canApplyToBrokerCover(
    ReadView const& view,
    SLE::ConstRef sleBroker,
    Asset const& vaultAsset,
    STAmount const& amount,
    beast::Journal j,
    std::string_view logPrefix)
{
    XRPL_ASSERT(
        sleBroker && sleBroker->getType() == ltLOAN_BROKER,
        "xrpl::canApplyToBrokerCover : valid LoanBroker sle");
    XRPL_ASSERT(vaultAsset == amount.asset(), "xrpl::canApplyToBrokerCover : valid asset");

    if (!view.rules().enabled(fixCleanup3_2_0))
        return tesSUCCESS;

    if (amount == beast::kZero)
        return tecPRECISION_LOSS;

    int const coverScale = scale(sleBroker->at(sfCoverAvailable), vaultAsset);
    if (amount.isZeroAtScale(coverScale))
    {
        JLOG(j.warn()) << logPrefix << ": amount " << amount.getFullText()
                       << " rounds to zero at cover scale " << coverScale;
        return tecPRECISION_LOSS;
    }

    return tesSUCCESS;
}

namespace detail {

[[nodiscard]] int
getPosteriorBrokerCoverScale(SLE::ConstRef vault, SLE::ConstRef broker, Number const& delta)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::detail::getPosteriorBrokerCoverScale : valid Vault sle");
    XRPL_ASSERT(
        broker && broker->getType() == ltLOAN_BROKER,
        "xrpl::detail::getPosteriorBrokerCoverScale : valid LoanBroker sle");

    return posteriorAssetScale(
        getVaultVersion(vault),
        vault->at(sfAsset),
        getVaultBaseScale(vault),
        broker->at(sfCoverAvailable),
        delta);
}

[[nodiscard]] STAmount
roundToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& delta,
    Number::RoundingMode roundingMode)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::detail::roundToPosteriorBrokerCoverScale : valid Vault sle");
    XRPL_ASSERT(
        broker && broker->getType() == ltLOAN_BROKER,
        "xrpl::detail::roundToPosteriorBrokerCoverScale : valid LoanBroker sle");
    XRPL_ASSERT(
        delta.asset() == vault->at(sfAsset),
        "xrpl::detail::roundToPosteriorBrokerCoverScale : delta and Vault asset match");
    if (delta.integral())
        return delta;
    return roundToScale(delta, getPosteriorBrokerCoverScale(vault, broker, delta), roundingMode);
}

}  // namespace detail

[[nodiscard]] STAmount
creditToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    Number const& raw,
    Number::RoundingMode roundingMode)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::creditToPosteriorBrokerCoverScale : valid Vault sle");
    XRPL_ASSERT(
        broker && broker->getType() == ltLOAN_BROKER,
        "xrpl::creditToPosteriorBrokerCoverScale : valid LoanBroker sle");
    Asset const asset = vault->at(sfAsset);
    if (asset.integral())
    {
        NumberRoundModeGuard const rg(roundingMode);
        return STAmount{asset, raw};
    }

    Number const reference = broker->at(sfCoverAvailable);
    return detail::creditToPosteriorScale(
        asset, reference, getVaultBaseScale(vault), raw, roundingMode);
}

[[nodiscard]] STAmount
debitToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& amount,
    Number::RoundingMode roundingMode)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::debitToPosteriorBrokerCoverScale : valid Vault sle");
    XRPL_ASSERT(
        broker && broker->getType() == ltLOAN_BROKER,
        "xrpl::debitToPosteriorBrokerCoverScale : valid LoanBroker sle");
    XRPL_ASSERT(
        amount.asset() == vault->at(sfAsset),
        "xrpl::debitToPosteriorBrokerCoverScale : amount and Vault asset match");
    XRPL_ASSERT(!amount.negative(), "xrpl::debitToPosteriorBrokerCoverScale : non-negative amount");
    return -detail::roundToPosteriorBrokerCoverScale(vault, broker, -amount, roundingMode);
}

[[nodiscard]] TER
checkOptionalBrokerCoverInflow(
    Rules const& rules,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& amount)
{
    XRPL_ASSERT(
        vault && vault->getType() == ltVAULT,
        "xrpl::checkOptionalBrokerCoverInflow : valid Vault sle");
    XRPL_ASSERT(
        broker && broker->getType() == ltLOAN_BROKER,
        "xrpl::checkOptionalBrokerCoverInflow : valid LoanBroker sle");
    XRPL_ASSERT(
        amount.asset() == vault->at(sfAsset),
        "xrpl::checkOptionalBrokerCoverInflow : amount and Vault asset match");
    XRPL_ASSERT(!amount.negative(), "xrpl::checkOptionalBrokerCoverInflow : non-negative amount");
    if (getVaultVersion(vault) != VaultVersion::FixedPrecision)
        return tesSUCCESS;

    // amount is the effective credit (already floored on the posterior
    // CoverAvailable grid by creditToPosteriorBrokerCoverScale); rounding it
    // again as a standalone delta could hide a crossing.
    STAmount const& rounded = amount;
    int const baseScale = getVaultBaseScale(vault);
    // This runs before the depositor's balance is checked, so CoverAvailable
    // plus the amount can pass the largest amount an XRP or MPT asset is able
    // to hold. getPosteriorBrokerCoverScale throws when it converts such a sum
    // to the asset. The Open limit of an XRP or MPT Vault is below that
    // maximum, so such an inflow is over the limit.
    // Pre-fixLendingProtocolV1_2: the exception escaped the transactor and the
    // framework reported tefEXCEPTION. Kept so ledger replay matches.
    auto const maybePosteriorScale = computeIfRepresentable(
        rules, [&] { return detail::getPosteriorBrokerCoverScale(vault, broker, rounded); });
    // Keep this explicit even though the Open-limit capacity check below rejects
    // every coarsening transition too. The protocol defines both conditions
    // independently.
    if (!maybePosteriorScale || *maybePosteriorScale != baseScale)
        return tecLIMIT_EXCEEDED;

    Number const posterior = [&] {
        NumberRoundModeGuard const rg(Number::RoundingMode::TowardsZero);
        return broker->at(sfCoverAvailable) + rounded;
    }();
    if (posterior > getVaultOpenLimit(vault))
        return tecLIMIT_EXCEEDED;
    return tesSUCCESS;
}

void
adjustBrokerDebtTotal(
    SLE::Ref brokerSle,
    SLE::ConstRef vaultSle,
    Number const& delta,
    int vaultScale)
{
    // On FixedPrecision Vaults, LoanSet adds principal to DebtTotal exactly, LoanPay and default
    // subtract exact amounts. Thus DebtTotal must not be rounded coarser than the base scale.
    if (getVaultVersion(vaultSle) == VaultVersion::FixedPrecision)
    {
        brokerSle->at(sfDebtTotal) += delta;
    }
    else
    {
        adjustImpreciseNumber(brokerSle->at(sfDebtTotal), delta, vaultSle->at(sfAsset), vaultScale);
    }
}

Number
minimumBrokerCover(Number const& debtTotal, TenthBips32 coverRateMinimum, SLE::ConstRef vaultSle)
{
    XRPL_ASSERT(
        vaultSle && vaultSle->getType() == ltVAULT, "xrpl::minimumBrokerCover : valid Vault sle");
    NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
    return roundToAsset(
        vaultSle->at(sfAsset),
        tenthBipsOfValue(debtTotal, coverRateMinimum),
        getVaultBaseScale(vaultSle));
}

bool
checkLendingProtocolDependencies(Rules const& rules, STTx const& tx)
{
    if (!rules.enabled(featureSingleAssetVault))
        return false;

    if (!rules.enabled(featureMPTokensV1))
        return false;

    if (tx.isFieldPresent(sfDomainID) && !rules.enabled(featurePermissionedDomains))
        return false;

    return true;
}

LoanBrokerAndVault
readLoanBrokerAndVault(ReadView const& view, SLE::ConstRef loanSle)
{
    XRPL_ASSERT(
        loanSle && loanSle->getType() == ltLOAN, "xrpl::readLoanBrokerAndVault : valid Loan sle");
    auto broker = view.read(keylet::loanBroker(loanSle->at(sfLoanBrokerID)));
    if (!broker)
        return {};

    auto vault = view.read(keylet::vault(broker->at(sfVaultID)));
    return {.broker = std::move(broker), .vault = std::move(vault)};
}

std::optional<MPTIssue>
loanCountedIssue(Rules const& rules, SLE::ConstRef vaultSle)
{
    if (!rules.enabled(fixLendingProtocolV1_2) ||
        getVaultVersion(vaultSle) != VaultVersion::FixedPrecision)
        return std::nullopt;

    Asset const asset = vaultSle->at(sfAsset);
    if (!asset.holds<MPTIssue>())
        return std::nullopt;
    return asset.get<MPTIssue>();
}

std::optional<LoanDefaultFreezeExemptAccounts>
getLoanDefaultFreezeExemptAccounts(ReadView const& view, STTx const& tx)
{
    if (tx.getTxnType() != ttLOAN_MANAGE || !tx.isFlag(tfLoanDefault) ||
        !view.rules().enabled(fixCleanup3_4_0))
        return std::nullopt;

    // Unlike the broker/vault lookups below, the submitter picks the LoanID,
    // so a nonexistent Loan is an ordinary (if unusual) input, not a
    // structural impossibility -- exercised directly in LendingHelpers_test.
    auto const loanSle = view.read(keylet::loan(tx[sfLoanID]));
    if (!loanSle)
        return std::nullopt;

    // A Loan cannot outlive its LoanBroker and a LoanBroker cannot outlive its Vault,
    // because LoanBrokerDelete and VaultDelete both refuse. So both lookups succeed.
    auto const [brokerSle, vaultSle] = readLoanBrokerAndVault(view, loanSle);
    if (!brokerSle || !vaultSle)
        return std::nullopt;  // LCOV_EXCL_LINE

    Asset const vaultAsset = vaultSle->at(sfAsset);
    return LoanDefaultFreezeExemptAccounts{
        .issuer = vaultAsset.getIssuer(),
        .broker = brokerSle->at(sfAccount),
        .vault = vaultSle->at(sfAccount),
        .asset = vaultAsset,
    };
}

LoanPaymentParts&
LoanPaymentParts::operator+=(LoanPaymentParts const& other)
{
    XRPL_ASSERT(

        other.principalPaid >= beast::kZero,
        "xrpl::LoanPaymentParts::operator+= : other principal "
        "non-negative");
    XRPL_ASSERT(
        other.interestPaid >= beast::kZero,
        "xrpl::LoanPaymentParts::operator+= : other interest paid "
        "non-negative");
    XRPL_ASSERT(
        other.feePaid >= beast::kZero,
        "xrpl::LoanPaymentParts::operator+= : other fee paid "
        "non-negative");

    principalPaid += other.principalPaid;
    interestPaid += other.interestPaid;
    valueChange += other.valueChange;
    feePaid += other.feePaid;
    return *this;
}

bool
LoanPaymentParts::operator==(LoanPaymentParts const& other) const
{
    return principalPaid == other.principalPaid && interestPaid == other.interestPaid &&
        valueChange == other.valueChange && feePaid == other.feePaid;
}

/* Converts annualized interest rate to per-payment-period rate.
 * The rate is prorated based on the payment interval in seconds.
 *
 * Equation (1) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
loanPeriodicRate(TenthBips32 interestRate, std::uint32_t paymentInterval)
{
    // Need floating point math, since we're dividing by a large number
    return tenthBipsOfValue(Number(paymentInterval), interestRate) / kSecondsInYear;
}

/* Checks if a value is already rounded to the specified scale.
 * Returns true if rounding down and rounding up produce the same result,
 * indicating no further precision exists beyond the scale.
 */
bool
isRounded(Asset const& asset, Number const& value, std::int32_t scale)
{
    return roundToAsset(asset, value, scale, Number::RoundingMode::Downward) ==
        roundToAsset(asset, value, scale, Number::RoundingMode::Upward);
}

namespace {

// True if an IOU value has no digits below 10^scale. Unlike isRounded, this does not first fit the
// value into an STAmount's 16 digits, so it also holds for a sum of rounded parts that needs a
// 17th digit, such as a late or full payment's amount due on a loan near the Open limit.
[[maybe_unused]] bool
isOnScaleGrid(Asset const& asset, Number const& value, std::int32_t scale)
{
    if (asset.integral())
        return isRounded(asset, value, scale);
    if (value == beast::kZero || value.exponent() >= scale)
        return true;
    // value is mantissa * 10^exponent; the digits below 10^scale are the low
    // (scale - exponent) digits of the mantissa, which has at most 19.
    auto const lowDigits = scale - value.exponent();
    if (lowDigits > 19)
        return false;
    std::uint64_t divisor = 1;
    for (int i = 0; i < lowDigits; ++i)
        divisor *= 10;
    auto const mantissa = value.mantissa();
    auto const magnitude = static_cast<std::uint64_t>(mantissa < 0 ? -mantissa : mantissa);
    return magnitude % divisor == 0;
}

}  // namespace

bool
fitsAtLoanScale(Asset const& asset, Number const& total, std::int32_t loanScale)
{
    if (asset.native())
        return total <= Number{kInitialXrp.drops()};
    if (asset.holds<MPTIssue>())
        return total <= Number{static_cast<std::int64_t>(kMaxMpTokenAmount)};
    return total < Number{1, 16 + loanScale};
}

[[nodiscard]] bool
isPaymentLate(ReadView const& view, SLE::ConstRef loanSle)
{
    // A paid-off loan has a zero due date, which would read as expired.
    if (loanSle->at(sfPaymentRemaining) == 0)
        return false;

    return hasExpired(
        view,
        loanSle->at(sfNextPaymentDueDate),
        view.rules().enabled(fixCleanup3_4_0) ? ExpiryComparison::Exclusive
                                              : ExpiryComparison::Inclusive);
}

namespace instant_recognition {

AccountingDeltas
loanOriginationDeltas(Number const& principalRequested, Number const& interestDue)
{
    return {.assetsTotalDelta = interestDue, .debtTotalDelta = principalRequested + interestDue};
}

bool
loanOriginationExceedsVaultMaximum(
    Number const& vaultMaximum,
    Number const& vaultTotal,
    Number const& interestDue)
{
    return vaultMaximum != 0 && interestDue > vaultMaximum - vaultTotal;
}

/*
XLS-66 section 3.2.3.2, defines the default amount as

DefaultAmount = (Loan.PrincipalOutstanding + Loan.InterestOutstanding)

Which is equivalent to (Loan.TotalValueOutstanding - Loan.ManagementFeeOutstanding)
*/
Number
loanVaultExposure(SLE::ConstRef loanSle)
{
    return loanSle->at(sfTotalValueOutstanding) - loanSle->at(sfManagementFeeOutstanding);
}

AccountingDeltas
loanPaymentDeltas(LoanPaymentParts const& parts)
{
    return {
        .assetsTotalDelta = parts.valueChange,
        .debtTotalDelta = (parts.principalPaid + parts.interestPaid) - parts.valueChange,
    };
}

}  // namespace instant_recognition

namespace cash_basis {

AccountingDeltas
loanOriginationDeltas(Number const& principalRequested)
{
    return {.assetsTotalDelta = kNumZero, .debtTotalDelta = principalRequested};
}

/*
 * Under CashBasis accounting, Loan default amount is:
 *
 * DefaultAmount = Loan.PrincipalOutstanding
 */
Number
loanVaultExposure(SLE::ConstRef loanSle)
{
    return loanSle->at(sfPrincipalOutstanding);
}

AccountingDeltas
loanPaymentDeltas(LoanPaymentParts const& parts)
{
    return {.assetsTotalDelta = parts.interestPaid, .debtTotalDelta = parts.principalPaid};
}

}  // namespace cash_basis

namespace {

// Cash-basis accounting applies to Vaults created under
// featureLendingProtocolV1_1 or a later version. Vaults created before
// activation keep instant interest recognition forever.
bool
cashBasisEnabled(SLE::ConstRef vaultSle)
{
    return getVaultVersion(vaultSle) >= VaultVersion::CashBasis;
}

}  // namespace

AccountingDeltas
loanOriginationDeltas(
    SLE::ConstRef vaultSle,
    Number const& principalRequested,
    Number const& interestDue)
{
    return cashBasisEnabled(vaultSle)
        ? cash_basis::loanOriginationDeltas(principalRequested)
        : instant_recognition::loanOriginationDeltas(principalRequested, interestDue);
}

bool
loanOriginationExceedsVaultMaximum(
    SLE::ConstRef vaultSle,
    Number const& vaultTotal,
    Number const& interestDue)
{
    // Cash-basis origination doesn't recognize interest into AssetsTotal, so
    // interest due can never push the vault past AssetsMaximum at origination.
    if (cashBasisEnabled(vaultSle))
        return false;

    auto const vaultMaximum = vaultSle->at(sfAssetsMaximum);
    return instant_recognition::loanOriginationExceedsVaultMaximum(
        vaultMaximum, vaultTotal, interestDue);
}

Number
loanVaultExposure(SLE::ConstRef vaultSle, SLE::ConstRef loanSle)
{
    return cashBasisEnabled(vaultSle) ? cash_basis::loanVaultExposure(loanSle)
                                      : instant_recognition::loanVaultExposure(loanSle);
}

AccountingDeltas
loanPaymentDeltas(SLE::ConstRef vaultSle, LoanPaymentParts const& parts)
{
    return cashBasisEnabled(vaultSle) ? cash_basis::loanPaymentDeltas(parts)
                                      : instant_recognition::loanPaymentDeltas(parts);
}

namespace detail {

void
LoanStateDeltas::nonNegative()
{
    if (principal < beast::kZero)
        principal = kNumZero;
    if (interest < beast::kZero)
        interest = kNumZero;
    if (managementFee < beast::kZero)
        managementFee = kNumZero;
}

/* Computes (1 + r)^n - 1 accurately even for near-zero r, where direct
 * subtraction of `power(1 + r, n) - 1` suffers catastrophic cancellation.
 *
 * The binomial expansion gives
 *   (1 + r)^n - 1 = sum_{k=1}^{n} C(n,k) r^k
 *                 = nr + C(n,2) r^2 + ... + r^n
 * which is a sum of positive terms when r >= 0, avoiding cancellation.
 * Each term is computed from the previous via
 *   term_{k+1} = term_k * r * (n - k) / (k + 1)
 *
 * The loop terminates early once the next term is below Number precision.
 */
Number
computePowerMinusOne(Number const& periodicRate, std::uint32_t paymentsRemaining)
{
    XRPL_ASSERT_PARTS(
        periodicRate >= beast::kZero,
        "xrpl::detail::computePowerMinusOne",
        "periodicRate is non-negative");

    if (paymentsRemaining == 0 || periodicRate == beast::kZero)
        return kNumZero;

    // k = 1 term: C(n, 1) * r = n * r
    Number term = paymentsRemaining * periodicRate;
    Number sum = term;
    for (std::uint32_t k = 1; k < paymentsRemaining; ++k)
    {
        // term_{k+1} from term_k: multiply by r * (n - k) / (k + 1)
        term = term * periodicRate * (paymentsRemaining - k) / (k + 1);
        Number const next = sum + term;
        // adding this term fell below Number's precision
        if (next == sum)
            break;
        sum = next;
    }
    return sum;
}

/* Hybrid evaluator of (1 + r)^n - 1.
 *
 * The closed-form `power(1 + r, n) - 1` loses sig digits to cancellation
 * when `r * n` is small: the result `~r*n` sits well below the `1` that
 * dominates `(1+r)^n`, so most of Number's stored precision is consumed
 * by the leading `1`.
 *
 * A threshold of `1e-9` preserves the closed-form path for any rate the
 *  lending code actually sees in practice (fixtures at moderate rates are bit-exact),
 * while routing the pathological near-zero regime through the binomial
 * expansion where cancellation is severe.
 */
Number
computePowerMinusOneHybrid(Number const& periodicRate, std::uint32_t paymentsRemaining)
{
    XRPL_ASSERT_PARTS(
        periodicRate >= beast::kZero,
        "xrpl::detail::computePowerMinusOneHybrid",
        "periodicRate is non-negative");

    if (paymentsRemaining == 0 || periodicRate == beast::kZero)
        return kNumZero;

    // Threshold 1e-9 retains ~10 sig digits of (1+r)^n - 1 against
    // Number's 19-digit mantissa: the leading "1" of (1+r)^n consumes
    // ~log10(1/(r*n)) digits before the subtraction. Above this point
    // closed form is accurate and ~30-500x faster than the binomial
    // expansion.
    Number const cancellationThreshold{1, -9};
    if (paymentsRemaining * periodicRate >= cancellationThreshold)
        return power(1 + periodicRate, paymentsRemaining) - 1;

    return computePowerMinusOne(periodicRate, paymentsRemaining);
}

namespace {

/* value / 2^fractionBits rounded to nearest, independent of the caller's rounding mode. */
Number
fixedPointToNumber(boost::multiprecision::cpp_int const& value, int fractionBits)
{
    namespace mp = boost::multiprecision;
    using Int = mp::cpp_int;

    XRPL_ASSERT_PARTS(
        value >= 0 && fractionBits >= 0,
        "xrpl::detail::fixedPointToNumber",
        "valid fixed-point value");
    if (value == 0)
        return kNumZero;

    NumberRoundModeGuard const guard{Number::RoundingMode::ToNearest};

    // Decimal exponent guess from log10(2) ~ 0.30103; off by at most one, fixed below.
    // 64-bit product: the exponent reaches about 10^5.
    std::int64_t const binaryExp = static_cast<std::int64_t>(mp::msb(value)) - fractionBits;
    auto exp10 = static_cast<int>(binaryExp * 30103 / 100000);
    if (binaryExp < 0 && (binaryExp * 30103) % 100000 != 0)
        --exp10;

    constexpr std::uint64_t kDigits18 = 1'000'000'000'000'000'000ULL;
    constexpr std::uint64_t kDigits19 = 10'000'000'000'000'000'000ULL;

    // q = floor(value / 2^fractionBits / 10^x), rem / den its fractional part.
    // Leading digit at 10^exp10, so a 19-digit q has x = exp10 - 18.
    int x = exp10 - 18;
    Int num = value;
    Int den = Int{1} << fractionBits;
    if (x >= 0)
    {
        den *= mp::pow(Int{10}, x);
    }
    else
    {
        num *= mp::pow(Int{10}, -x);
    }
    Int q;
    Int rem;
    mp::divide_qr(num, den, q, rem);

    // Fix the guess one decimal digit at a time, keeping
    // value / 2^fractionBits = (q + rem / den) * 10^x.
    auto const dropDigit = [&] {
        rem += (q % 10) * den;
        q /= 10;
        den *= 10;
        ++x;
    };
    while (q >= kDigits19)
        dropDigit();
    while (q < kDigits18)
    {
        Int digit;
        mp::divide_qr(rem * 10, den, digit, rem);
        q = q * 10 + digit;
        --x;
    }

    if (q >= Number::kMaxRep)
    {
        // Above kMaxRep a Number mantissa is a multiple of 10, so the
        // neighbors of a value below kMaxRepUp are kMaxRep and kMaxRepUp.
        // Choose the nearer one; the midpoint is kMaxRep + 1.5.
        if (q < Number::kMaxRepUp)
        {
            Int const twiceAbove = ((q - Number::kMaxRep) * den + rem) * 2;
            if (twiceAbove < den * 3)
                return Number{static_cast<std::int64_t>(Number::kMaxRep), x};
            return Number{static_cast<std::int64_t>(Number::kMaxRepUp / 10), x + 1};
        }
        // At kMaxRepUp or above, round to 18 digits.
        dropDigit();
    }

    XRPL_ASSERT_PARTS(
        q >= kDigits18 / 10 && q < Number::kMaxRep,
        "xrpl::detail::fixedPointToNumber",
        "q fits a Number");

    // Round to nearest, ties to even. q + 1 still fits: q < kMaxRep here, and
    // an 18-digit q + 1 is at most 10^18.
    Int const twiceRem = rem * 2;
    if (twiceRem > den || (twiceRem == den && mp::bit_test(q, 0)))
        ++q;
    return Number{q.convert_to<std::int64_t>(), x};
}

}  // namespace

/* Computes (1 + r)^n - 1 in exact fixed-point integers.
 *
 * With f(m) = (1 + r)^m - 1 the identities
 *   f(2m)  = f(m) * (f(m) + 2)
 *   f(m+1) = f(m) + r + f(m) * r
 * need neither 1 + r nor a subtraction, so no digits cancel. n is read from
 * its most significant bit: double for every bit, multiply by 1 + r for a set
 * bit. Values are integers scaled by 2^B. Each product is exact and is then
 * shifted right by B, which drops bits, so every result is slightly low.
 *
 * B keeps about 125 significant bits of r, plus one bit for every bit that
 * r * n has above 2^8. The relative error of f is below 2^-80: it doubles at
 * most 32 times through the doublings, and the error of r is magnified at most
 * by about r * n, which the extra bits of B make up for. B is never below 125,
 * so a rate of 1 or more, where f >= 1, keeps the same relative error.
 *
 * A tiny r * n (estimated below 2^-81) skips the fixed point: n * r is within the bound.
 * This keeps B under about 240 bits.
 *
 * r * n is capped at kMaxRTimesN so f < e^(r * n) fits a Number; below that f has under
 * about 108,000 bits.
 */
Number
computePowerMinusOneExact(Number const& r, std::uint32_t n)
{
    namespace mp = boost::multiprecision;
    using Int = mp::cpp_int;

    XRPL_ASSERT_PARTS(
        r >= beast::kZero, "xrpl::detail::computePowerMinusOneExact", "r is non-negative");

    // Unreachable (rates are unsigned); guards the mantissa read if the assert is compiled out.
    if (n == 0 || r <= beast::kZero)
        return kNumZero;

    // rTimesN must not depend on the caller's rounding mode either.
    NumberRoundModeGuard const guard{Number::RoundingMode::ToNearest};

    // f < e^(r * n) must stay below 10^kMaxExponent.
    constexpr std::int64_t kMaxRTimesN = 75'000;
    static_assert(kMaxRTimesN * 434'295 / 1'000'000 < Number::kMaxExponent);
    Number const rTimesN = r * n;
    if (rTimesN > Number{kMaxRTimesN})
        Throw<std::overflow_error>("computePowerMinusOneExact: result is out of range");
    if (n == 1)
        return r;

    // r = m * 10^e
    auto const m = static_cast<std::uint64_t>(r.mantissa());
    int const e = r.exponent();

    // log2 estimate: at most 2 above, less than 1 below the true value.
    auto const log2Of = [](Number const& x) {
        return std::bit_width(static_cast<std::uint64_t>(x.mantissa())) +
            static_cast<int>(std::int64_t{x.exponent()} * 332193 / 100000);
    };

    // r * n < 2^-81: n * r is within the error bound (see above). The +1 after * 1000 keeps
    // the result above n * r, so a tie rounds up.
    if (log2Of(rTimesN) < -82)
    {
        Int const scaled = Int{n} * m * 1000 + 1;
        Number const nearest = fixedPointToNumber(scaled, 0);
        return Number{nearest.mantissa(), nearest.exponent() + e - 3};
    }

    // B as described above; never below kRateBits so f >= 1 keeps the same bound.
    constexpr int kRateBits = 125;
    constexpr int kBaseRTimesNBits = 8;
    int const extraBits = std::max(0, log2Of(rTimesN) + 1 - kBaseRTimesNBits);
    int const fractionBits = std::max(kRateBits, kRateBits + extraBits - log2Of(r));

    static Int const kTen{10};
    Int const rate = e >= 0 ? (Int{m} * mp::pow(kTen, e)) << fractionBits
                            : (Int{m} << fractionBits) / mp::pow(kTen, -e);
    Int const two = Int{2} << fractionBits;

    // The leading bit of n is set and gives f(1) = r.
    Int f = rate;
    for (int bit = std::bit_width(n) - 2; bit >= 0; --bit)
    {
        f = (f * (f + two)) >> fractionBits;
        if (((n >> bit) & 1U) != 0)
            f += rate + ((f * rate) >> fractionBits);
    }

    return fixedPointToNumber(f, fractionBits);
}

/* Computes the payment factor used in standard amortization formulas.
 * This factor converts principal to periodic payment amount.
 *
 * Equation (6) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
computePaymentFactor(
    Rules const& rules,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining)
{
    if (paymentsRemaining == 0)
        return kNumZero;

    // For zero interest, payment factor is simply 1/paymentsRemaining
    if (periodicRate == beast::kZero)
        return Number{1} / paymentsRemaining;

    if (rules.enabled(fixCleanup3_2_0))
    {
        Number const raisedRateMinusOne = rules.enabled(fixLendingProtocolV1_2)
            ? computePowerMinusOneExact(periodicRate, paymentsRemaining)
            : computePowerMinusOneHybrid(periodicRate, paymentsRemaining);
        Number const raisedRate = 1 + raisedRateMinusOne;

        return (periodicRate * raisedRate) / raisedRateMinusOne;
    }

    // Pre-fixCleanup3_2_0: direct subtraction `(1+r)^n - 1` suffers
    // catastrophic cancellation at near-zero rates. Retained for
    // amendment-gated bit-exact pre-fix behavior.
    Number const raisedRate = power(1 + periodicRate, paymentsRemaining);

    return (periodicRate * raisedRate) / (raisedRate - 1);
}

/* Calculates the periodic payment amount using standard amortization formula.
 * For interest-free loans, returns principal divided equally across payments.
 *
 * Equation (7) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
loanPeriodicPayment(
    Rules const& rules,
    Number const& principalOutstanding,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining)
{
    if (principalOutstanding == 0 || paymentsRemaining == 0)
        return 0;

    // Interest-free loans: equal principal payments
    if (periodicRate == beast::kZero)
        return principalOutstanding / paymentsRemaining;

    return principalOutstanding * computePaymentFactor(rules, periodicRate, paymentsRemaining);
}

/* Reverse-calculates principal from periodic payment amount.
 * Used to determine theoretical principal at any point in the schedule.
 *
 * Equation (10) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
loanPrincipalFromPeriodicPayment(
    Rules const& rules,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining)
{
    if (paymentsRemaining == 0)
        return kNumZero;

    if (periodicRate == 0)
        return periodicPayment * paymentsRemaining;

    return periodicPayment / computePaymentFactor(rules, periodicRate, paymentsRemaining);
}

/*
 * Computes the interest and management fee parts from interest amount.
 *
 * Equation (33) from XLS-66 spec, Section A-2 Equation Glossary
 */
std::pair<Number, Number>
computeInterestAndFeeParts(
    Rules const& rules,
    Asset const& asset,
    Number const& interest,
    TenthBips16 managementFeeRate,
    std::int32_t loanScale)
{
    auto const fee = computeManagementFee(rules, asset, interest, managementFeeRate, loanScale);

    return std::make_pair(interest - fee, fee);
}

namespace {

/* The rounding of a charge to the borrower: late interest, full payment interest, and the
 * overpayment fee and interest. fixLendingProtocolV1_2 rounds it up, in the vault's favour, so a
 * rate above 0 charges at least one unit. Otherwise it keeps the rounding it had before.
 */
Number::RoundingMode
chargeRounding(Rules const& rules, Number::RoundingMode before = Number::getround())
{
    return rules.enabled(fixLendingProtocolV1_2) ? Number::RoundingMode::Upward : before;
}

/* The rounding of each step that computes a charge before it is rounded to the loan scale.
 * fixLendingProtocolV1_2 rounds the steps down, so the computed charge is never above the exact
 * one and rounding it up gives the exact charge rounded up. Rounding the steps up would lift an
 * exact whole unit just above it, and charge one unit more.
 */
Number::RoundingMode
chargeStepRounding(Rules const& rules, Number::RoundingMode before = Number::getround())
{
    return rules.enabled(fixLendingProtocolV1_2) ? Number::RoundingMode::Downward : before;
}

}  // namespace

/* Rounds a raw (unrounded) interest amount to the loan's scale, then splits
 * the rounded amount into net interest (to the vault) and management fee (to
 * the broker).
 *
 * This is the common "round then split" step shared by late payment, full
 * payment, and overpayment interest calculations.
 */
std::pair<Number, Number>
roundAndSplitInterest(
    Rules const& rules,
    Asset const& asset,
    Number const& rawInterest,
    TenthBips16 managementFeeRate,
    std::int32_t loanScale,
    Number::RoundingMode mode = Number::getround())
{
    auto const interest = roundToAsset(asset, rawInterest, loanScale, mode);
    return computeInterestAndFeeParts(rules, asset, interest, managementFeeRate, loanScale);
}

/* Calculates penalty interest accrued on overdue payments.
 * Returns 0 if payment is not late.
 *
 * Equation (16) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
loanLatePaymentInterest(
    Number const& principalOutstanding,
    TenthBips32 lateInterestRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t nextPaymentDueDate)
{
    if (principalOutstanding == beast::kZero)
        return kNumZero;

    if (lateInterestRate == TenthBips32{0})
        return kNumZero;

    auto const now = parentCloseTime.time_since_epoch().count();

    // If the payment is not late by any amount of time, then there's no late
    // interest
    if (now <= nextPaymentDueDate)
        return kNumZero;

    // Equation (3) from XLS-66 spec, Section A-2 Equation Glossary
    auto const secondsOverdue = now - nextPaymentDueDate;

    auto const rate = loanPeriodicRate(lateInterestRate, secondsOverdue);

    return principalOutstanding * rate;
}

/* Calculates penalty interest for a late payment so that, over a catch-up of
 * several overdue instalments, each overdue second is charged once on the
 * principal outstanding at that second.
 *
 * The principal left after this payment is charged for at most one payment
 * interval; the next late payment, whose due date is one interval later,
 * charges it from there. The principal this payment repays is charged for
 * every overdue second:
 *
 *   late = rate x [P x min(now - d, I) + dP x max(0, now - d - I)]
 *
 * Returns 0 if the payment is not late.
 */
Number
loanLatePaymentInterest(
    Number const& principalOutstanding,
    Number const& principalRepaid,
    TenthBips32 lateInterestRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t nextPaymentDueDate,
    std::uint32_t paymentInterval)
{
    XRPL_ASSERT(
        principalRepaid >= beast::kZero && principalRepaid <= principalOutstanding,
        "xrpl::detail::loanLatePaymentInterest : valid principal repaid");

    auto const now = parentCloseTime.time_since_epoch().count();
    if (principalOutstanding == beast::kZero || lateInterestRate == TenthBips32{0} ||
        now <= nextPaymentDueDate)
        return kNumZero;

    auto const secondsOverdue = now - nextPaymentDueDate;
    Number lateInterest;
    // Repaying all the principal, or paying within one interval, charges all of it every overdue
    // second. Otherwise all of it is charged for one interval, and the repaid part for the rest.
    if (principalRepaid == principalOutstanding || secondsOverdue <= paymentInterval)
    {
        lateInterest = loanLatePaymentInterest(
            principalOutstanding, lateInterestRate, parentCloseTime, nextPaymentDueDate);
    }
    else
    {
        lateInterest = principalOutstanding * loanPeriodicRate(lateInterestRate, paymentInterval) +
            principalRepaid * loanPeriodicRate(lateInterestRate, secondsOverdue - paymentInterval);
    }

    // The payment is late, and both the rate and the principal outstanding are
    // above zero, so the late interest is too.
    XRPL_ASSERT(
        lateInterest > beast::kZero,
        "xrpl::detail::loanLatePaymentInterest : positive late interest");
    return lateInterest;
}

/* Calculates interest accrued since the last payment based on time elapsed.
 * Returns 0 if loan is paid ahead of schedule.
 *
 * Equation (27) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
loanAccruedInterest(
    Number const& principalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t startDate,
    std::uint32_t prevPaymentDate,
    std::uint32_t paymentInterval)
{
    if (periodicRate == beast::kZero)
        return kNumZero;

    if (paymentInterval == 0)
        return kNumZero;

    auto const lastPaymentDate = std::max(prevPaymentDate, startDate);
    auto const now = parentCloseTime.time_since_epoch().count();

    // If the loan has been paid ahead, then "lastPaymentDate" is in the future,
    // and no interest has accrued.
    if (now <= lastPaymentDate)
        return kNumZero;

    // Equation (4) from XLS-66 spec, Section A-2 Equation Glossary
    auto const secondsSinceLastPayment = now - lastPaymentDate;

    // Division is more likely to introduce rounding errors, which will then get
    // amplified by multiplication. Therefore, we first multiply, and only then
    // divide.
    return principalOutstanding * periodicRate * secondsSinceLastPayment / paymentInterval;
}

/* Applies a payment to the loan state and returns the breakdown of amounts
 * paid.
 *
 * This is the core function that updates the Loan ledger object fields based on
 * a computed payment.
 */
LoanPaymentParts
doPayment(ExtendedPaymentComponents const& payment, SLE::Ref loan)
{
    auto totalValueOutstandingProxy = loan->at(sfTotalValueOutstanding);
    auto principalOutstandingProxy = loan->at(sfPrincipalOutstanding);
    auto managementFeeOutstandingProxy = loan->at(sfManagementFeeOutstanding);
    auto paymentRemainingProxy = loan->at(sfPaymentRemaining);
    auto prevPaymentDateProxy = loan->at(sfPreviousPaymentDueDate);
    auto nextDueDateProxy = loan->at(sfNextPaymentDueDate);
    std::uint32_t const paymentInterval = loan->at(sfPaymentInterval);

    XRPL_ASSERT_PARTS(nextDueDateProxy, "xrpl::detail::doPayment", "Next due date proxy set");

    if (payment.specialCase == PaymentSpecialCase::Final)
    {
        XRPL_ASSERT_PARTS(
            principalOutstandingProxy == payment.trackedPrincipalDelta,
            "xrpl::detail::doPayment",
            "Full principal payment");
        XRPL_ASSERT_PARTS(
            totalValueOutstandingProxy == payment.trackedValueDelta,
            "xrpl::detail::doPayment",
            "Full value payment");
        XRPL_ASSERT_PARTS(
            managementFeeOutstandingProxy == payment.trackedManagementFeeDelta,
            "xrpl::detail::doPayment",
            "Full management fee payment");

        // Mark the loan as complete
        paymentRemainingProxy = 0;

        // Record when the final payment was made
        prevPaymentDateProxy = *nextDueDateProxy;

        // Clear the next due date. Setting it to 0 causes
        // it to be removed from the Loan ledger object, saving space.
        nextDueDateProxy = 0;

        // Zero out all tracked loan balances to mark the loan as paid off.
        // These will be removed from the Loan object since they're default
        // values.
        principalOutstandingProxy = 0;
        totalValueOutstandingProxy = 0;
        managementFeeOutstandingProxy = 0;
    }
    else
    {
        // For regular payments (not overpayments), advance the payment schedule
        if (payment.specialCase != PaymentSpecialCase::Extra)
        {
            paymentRemainingProxy -= 1;

            prevPaymentDateProxy = nextDueDateProxy;
            nextDueDateProxy += paymentInterval;
        }
        XRPL_ASSERT_PARTS(
            principalOutstandingProxy > payment.trackedPrincipalDelta,
            "xrpl::detail::doPayment",
            "Partial principal payment");
        XRPL_ASSERT_PARTS(
            totalValueOutstandingProxy > payment.trackedValueDelta,
            "xrpl::detail::doPayment",
            "Partial value payment");
        // Management fees are expected to be relatively small, and could get to
        // zero before the loan is paid off
        XRPL_ASSERT_PARTS(
            managementFeeOutstandingProxy >= payment.trackedManagementFeeDelta,
            "xrpl::detail::doPayment",
            "Valid management fee");

        // Apply the payment deltas to reduce the outstanding balances
        principalOutstandingProxy -= payment.trackedPrincipalDelta;
        totalValueOutstandingProxy -= payment.trackedValueDelta;
        managementFeeOutstandingProxy -= payment.trackedManagementFeeDelta;
    }

    // Principal can never exceed total value (principal is part of total value)
    XRPL_ASSERT_PARTS(
        static_cast<Number>(principalOutstandingProxy) <=
            static_cast<Number>(totalValueOutstandingProxy),
        "xrpl::detail::doPayment",
        "principal does not exceed total");

    XRPL_ASSERT_PARTS(
        static_cast<Number>(managementFeeOutstandingProxy) >= beast::kZero,
        "xrpl::detail::doPayment",
        "fee outstanding stays valid");

    return LoanPaymentParts{
        // Principal paid is straightforward - it's the tracked delta
        .principalPaid = payment.trackedPrincipalDelta,

        // Interest paid combines:
        // 1. Tracked interest from the amortization schedule
        //    (derived from the tracked deltas)
        // 2. Untracked interest (e.g., late payment penalties)
        .interestPaid = payment.trackedInterestPart() + payment.untrackedInterest,

        // Value change represents how the loan's total value changed beyond
        // normal amortization.
        .valueChange = payment.untrackedInterest,

        // Fee paid combines:
        // 1. Tracked management fees from the amortization schedule
        // 2. Untracked fees (e.g., late payment fees, service fees)
        .feePaid = payment.trackedManagementFeeDelta + payment.untrackedManagementFee,
    };
}

/* Simulates an overpayment to validate it won't break the loan's amortization.
 *
 * When a borrower pays more than the scheduled amount, the loan needs to be
 * re-amortized with a lower principal. This function performs that calculation
 * in a "sandbox" using temporary variables, allowing the caller to validate
 * the result before committing changes to the actual ledger.
 *
 * Without fixLendingProtocolV1_2 the function preserves accumulated rounding errors
 * across the re-amortization. With it, TotalValueOutstanding keeps the rounding
 * the old value held over the old payments, and ManagementFeeOutstanding falls
 * by the management share of the drop in gross interest, both in the vault's
 * favour. The value is the principal for a zero-interest loan, and never above
 * the old value nor below the principal. An overpayment that would leave no
 * principal is ignored.
 */
std::expected<std::pair<LoanPaymentParts, LoanProperties>, TER>
tryOverpayment(
    Rules const& rules,
    Asset const& asset,
    std::int32_t loanScale,
    ExtendedPaymentComponents const& overpaymentComponents,
    LoanState const& roundedOldState,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentRemaining,
    TenthBips16 const managementFeeRate,
    beast::Journal j)
{
    // Calculate what the loan state SHOULD be theoretically (at full precision)
    auto const theoreticalState = computeTheoreticalLoanState(
        rules, periodicPayment, periodicRate, paymentRemaining, managementFeeRate);

    // Rounding errors accumulated so far. Without fixLendingProtocolV1_2 they carry into the new
    // value and fee.
    auto const errors = roundedOldState - theoreticalState;

    // Compute the new principal by applying the overpayment to the theoretical
    // principal. Use max with 0 to ensure we never go negative.
    auto const newTheoreticalPrincipal = std::max(
        theoreticalState.principalOutstanding - overpaymentComponents.trackedPrincipalDelta,
        Number{0});

    // Compute new loan properties based on the reduced principal. This
    // recalculates the periodic payment, total value, and management fees
    // for the remaining payment schedule.
    auto newLoanProperties = computeLoanProperties(
        rules,
        asset,
        newTheoreticalPrincipal,
        periodicRate,
        paymentRemaining,
        managementFeeRate,
        loanScale);

    JLOG(j.debug()) << "new periodic payment: " << newLoanProperties.periodicPayment
                    << ", new total value: " << newLoanProperties.loanState.valueOutstanding
                    << ", first payment principal: " << newLoanProperties.firstPaymentPrincipal;

    // Calculate what the new loan state should be with the new periodic payment.

    auto const newTheoreticalState = [&] {
        auto const state = computeTheoreticalLoanState(
                               rules,
                               newLoanProperties.periodicPayment,
                               periodicRate,
                               paymentRemaining,
                               managementFeeRate) +
            errors;

        if (!rules.enabled(fixCleanup3_2_0))
            return state;

        // The new principal is known exactly: it is reduced by the overpayment's
        // principal portion. computeTheoreticalLoanState instead derives the
        // principal -- and, from it, the management fee and interest -- via a
        // lossy (P * factor) / factor round-trip. Pin the principal to the exact
        // value and re-derive the management fee from the exact interest gross
        // (value - principal), so the intermediate state is fully consistent with
        // the exact principal rather than the one-scale-unit-high round-trip.
        Number const principal =
            roundedOldState.principalOutstanding - overpaymentComponents.trackedPrincipalDelta;
        Number const managementFee =
            tenthBipsOfValue(state.valueOutstanding - principal, managementFeeRate);
        return constructLoanState(state.valueOutstanding, principal, managementFee);
    }();

    // Sum the parts directly: the theoretical state is off the loan grid, so
    // interestOutstanding() would assert.
    Number const newTheoreticalInterest =
        newTheoreticalState.interestDue + newTheoreticalState.managementFeeDue;

    JLOG(j.debug()) << "new theoretical value: " << newTheoreticalState.valueOutstanding
                    << ", principal: " << newTheoreticalState.principalOutstanding
                    << ", interest gross: " << newTheoreticalInterest;

    // Round the new state onto the loan scale.
    auto const principalOutstanding = std::clamp(
        roundToAsset(
            asset,
            newTheoreticalState.principalOutstanding,
            loanScale,
            Number::RoundingMode::Upward),
        kNumZero,
        roundedOldState.principalOutstanding);
    // A payment is still due, so the loan keeps principal for it.
    if (rules.enabled(fixLendingProtocolV1_2) && principalOutstanding <= beast::kZero)
    {
        JLOG(j.debug()) << "Principal overpayment would leave no principal with a payment "
                           "due. Ignore the overpayment";
        return std::unexpected(tesSUCCESS);
    }
    auto const [totalValueOutstanding, managementFeeOutstanding] = [&] {
        if (!rules.enabled(fixLendingProtocolV1_2))
        {
            auto const value = std::clamp(
                roundToAsset(
                    asset,
                    principalOutstanding + newTheoreticalInterest,
                    loanScale,
                    Number::RoundingMode::Upward),
                kNumZero,
                roundedOldState.valueOutstanding);
            auto const managementFee = std::clamp(
                roundToAsset(asset, newTheoreticalState.managementFeeDue, loanScale),
                kNumZero,
                roundedOldState.managementFeeDue);
            return std::make_pair(value, managementFee);
        }

        // A zero-interest loan is worth exactly its principal.
        if (periodicRate == 0)
            return std::make_pair(principalOutstanding, kNumZero);

        // The new payments plus the rounding the old value holds over the old payments, rounded up.
        // The old payments round down, since they are subtracted.
        Number const carriedValue = [&] {
            Number const newPayments = [&] {
                NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
                return newLoanProperties.periodicPayment * paymentRemaining;
            }();
            Number const oldPayments = [&] {
                NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
                return periodicPayment * paymentRemaining;
            }();
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            return roundToAsset(
                asset,
                newPayments + std::max(kNumZero, roundedOldState.valueOutstanding - oldPayments),
                loanScale,
                Number::RoundingMode::Upward);
        }();
        // Cap at the old value; floor at the principal so interest stays non-negative.
        auto const value = std::max(
            std::min(carriedValue, roundedOldState.valueOutstanding), principalOutstanding);

        // The fee falls by the management share of the drop in theoretical gross interest, rounded
        // up. The old gross rounds up and the new one down, so the drop is not understated.
        Number const feeCut = [&] {
            Number const oldGross = [&] {
                NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
                return (periodicPayment * paymentRemaining) - theoreticalState.principalOutstanding;
            }();
            Number const newGross = [&] {
                NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
                return (newLoanProperties.periodicPayment * paymentRemaining) -
                    newTheoreticalPrincipal;
            }();
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            return roundToAsset(
                asset,
                tenthBipsOfValue(oldGross - newGross, managementFeeRate),
                loanScale,
                Number::RoundingMode::Upward);
        }();
        // Floor at the old fee less the drop in gross interest, so the vault's net interest never
        // rises; cap at the old fee and at the gross interest.
        auto const managementFee = std::clamp(
            std::max(
                roundedOldState.managementFeeDue - feeCut,
                value - principalOutstanding - roundedOldState.interestDue),
            kNumZero,
            std::min(roundedOldState.managementFeeDue, value - principalOutstanding));
        XRPL_ASSERT_PARTS(
            value >= principalOutstanding + managementFee,
            "xrpl::detail::tryOverpayment",
            "value covers principal and fee");
        return std::make_pair(value, managementFee);
    }();

    auto const roundedNewState =
        constructLoanState(totalValueOutstanding, principalOutstanding, managementFeeOutstanding);

    // Update newLoanProperties so that checkLoanGuards can make an accurate
    // evaluation.
    newLoanProperties.loanState = roundedNewState;

    JLOG(j.debug()) << "new rounded value: " << roundedNewState.valueOutstanding
                    << ", principal: " << roundedNewState.principalOutstanding
                    << ", interest gross: " << roundedNewState.interestOutstanding();

    // check that the loan is still valid
    if (auto const ter = checkLoanGuards(
            asset,
            principalOutstanding,
            // The loan may have been created with interest, but for
            // small interest amounts, that may have already been paid
            // off. Check what's still outstanding. This should
            // guarantee that the interest checks pass.
            roundedNewState.interestOutstanding() != beast::kZero,
            paymentRemaining,
            newLoanProperties,
            j))
    {
        JLOG(j.debug()) << "Principal overpayment would cause the loan to be in "
                           "an invalid state. Ignore the overpayment";

        return std::unexpected(tesSUCCESS);
    }

    // Validate that all computed properties are reasonable. These checks should
    // never fail under normal circumstances, but we validate defensively.
    if (newLoanProperties.periodicPayment <= 0 ||
        newLoanProperties.loanState.valueOutstanding <= 0 ||
        newLoanProperties.loanState.managementFeeDue < 0)
    {
        // LCOV_EXCL_START
        JLOG(j.warn()) << "Overpayment not allowed: Computed loan "
                          "properties are invalid. Does "
                          "not compute. TotalValueOutstanding: "
                       << newLoanProperties.loanState.valueOutstanding
                       << ", PeriodicPayment : " << newLoanProperties.periodicPayment
                       << ", ManagementFeeOwedToBroker: "
                       << newLoanProperties.loanState.managementFeeDue;
        return std::unexpected(tesSUCCESS);
        // LCOV_EXCL_STOP
    }

    auto const deltas = roundedOldState - roundedNewState;

    // The change in loan management fee is equal to the change between the old
    // and the new outstanding management fees
    XRPL_ASSERT_PARTS(
        deltas.managementFee == roundedOldState.managementFeeDue - managementFeeOutstanding,
        "xrpl::detail::tryOverpayment",
        "no fee change");

    // Calculate how the loan's value changed due to the overpayment.
    // This should be negative (value decreased) or zero. A principal
    // overpayment should never increase the loan's value.
    // The value change is derived from the reduction in interest due to
    // the lower principal.
    // We do not consider the change in management fee here, since
    // management fees are excluded from the valueOutstanding.
    auto const valueChange = -deltas.interest;
    if (valueChange > 0)
    {
        JLOG(j.debug()) << "Principal overpayment would increase the value of "
                           "the loan. Ignore the overpayment";
        return std::unexpected(tesSUCCESS);
    }

    // Check each fee part: their sum can need more than 16 digits.
    XRPL_ASSERT_PARTS(
        isRounded(asset, overpaymentComponents.untrackedManagementFee, loanScale) &&
            isRounded(asset, overpaymentComponents.trackedManagementFeeDelta, loanScale),
        "xrpl::detail::tryOverpayment",
        "overpayment fee paid is valid");

    return std::make_pair(
        LoanPaymentParts{
            // Principal paid is the reduction in principal outstanding
            .principalPaid = deltas.principal,
            // Interest paid is the reduction in interest due
            .interestPaid = overpaymentComponents.untrackedInterest,
            // Value change includes both the reduction from paying down
            // principal (negative) and any untracked interest penalties
            // (positive, e.g., if the overpayment itself incurs a fee)
            .valueChange = valueChange + overpaymentComponents.untrackedInterest,
            // Fee paid includes both the reduction in tracked management fees
            // and any untracked fees on the overpayment itself
            .feePaid = overpaymentComponents.untrackedManagementFee +
                overpaymentComponents.trackedManagementFeeDelta,
        },
        newLoanProperties);
}

/* Validates and applies an overpayment to the loan state.
 *
 * This function acts as a wrapper around tryOverpayment(), performing the
 * re-amortization calculation in a sandbox (using temporary copies of the
 * loan state), then validating the results before committing them to the
 * actual ledger via the proxy objects.
 *
 * The two-step process (try in sandbox, then commit) ensures that if the
 * overpayment would leave the loan in an invalid state, we can reject it
 * gracefully without corrupting the ledger data.
 */
std::expected<LoanPaymentParts, TER>
doOverpayment(
    Rules const& rules,
    Asset const& asset,
    std::int32_t loanScale,
    ExtendedPaymentComponents const& overpaymentComponents,
    SLE::Ref loan,
    Number const& periodicRate,
    TenthBips16 const managementFeeRate,
    beast::Journal j)
{
    auto totalValueOutstandingProxy = loan->at(sfTotalValueOutstanding);
    auto principalOutstandingProxy = loan->at(sfPrincipalOutstanding);
    auto managementFeeOutstandingProxy = loan->at(sfManagementFeeOutstanding);
    auto periodicPaymentProxy = loan->at(sfPeriodicPayment);
    auto const paymentsRemaining = loan->at(sfPaymentRemaining);

    auto const loanState = constructLoanState(
        totalValueOutstandingProxy, principalOutstandingProxy, managementFeeOutstandingProxy);
    auto const periodicPayment = periodicPaymentProxy;
    JLOG(j.debug()) << "overpayment components:"
                    << ", totalValue before: " << *totalValueOutstandingProxy
                    << ", valueDelta: " << overpaymentComponents.trackedValueDelta
                    << ", principalDelta: " << overpaymentComponents.trackedPrincipalDelta
                    << ", managementFeeDelta: " << overpaymentComponents.trackedManagementFeeDelta
                    << ", interestPart: " << overpaymentComponents.trackedInterestPart()
                    << ", untrackedInterest: " << overpaymentComponents.untrackedInterest
                    << ", totalDue: " << overpaymentComponents.totalDue
                    << ", payments remaining :" << paymentsRemaining;

    // Attempt to re-amortize the loan with the overpayment applied.
    // This modifies the temporary copies, leaving the proxies unchanged.
    auto const ret = tryOverpayment(
        rules,
        asset,
        loanScale,
        overpaymentComponents,
        loanState,
        periodicPayment,
        periodicRate,
        paymentsRemaining,
        managementFeeRate,
        j);
    if (!ret)
        return std::unexpected(ret.error());

    auto const& [loanPaymentParts, newLoanProperties] = *ret;
    auto const newRoundedLoanState = newLoanProperties.loanState;

    // Safety check: the principal must have decreased. If it didn't (or
    // increased!), something went wrong in the calculation and we should
    // reject the overpayment.
    if (principalOutstandingProxy <= newRoundedLoanState.principalOutstanding)
    {
        // LCOV_EXCL_START
        JLOG(j.warn()) << "Overpayment not allowed: principal "
                       << "outstanding did not decrease. Before: " << *principalOutstandingProxy
                       << ". After: " << newRoundedLoanState.principalOutstanding;
        return std::unexpected(tesSUCCESS);
        // LCOV_EXCL_STOP
    }

    // The proxies still hold the original (pre-overpayment) values, which
    // allows us to compute deltas and verify they match what we expect
    // from the overpaymentComponents and loanPaymentParts.
    JLOG(j.debug()) << "valueChange: " << loanPaymentParts.valueChange
                    << ", totalValue before: " << *totalValueOutstandingProxy
                    << ", totalValue after: " << newRoundedLoanState.valueOutstanding
                    << ", totalValue delta: "
                    << (totalValueOutstandingProxy - newRoundedLoanState.valueOutstanding)
                    << ", principalDelta: " << overpaymentComponents.trackedPrincipalDelta
                    << ", principalPaid: " << loanPaymentParts.principalPaid
                    << ", Computed difference: "
                    << overpaymentComponents.trackedPrincipalDelta -
            (totalValueOutstandingProxy - newRoundedLoanState.valueOutstanding);

    // The three assertions below are invariants that only hold once
    // fixCleanup3_2_0 pins the new principal to the exact reduction
    // (oldPrincipal - trackedPrincipalDelta). Before the amendment, the lossy
    // (P * factor) / factor round-trip can leave the new principal one
    // scale-unit high, so these equalities do not hold on the pre-amendment
    // code path and must be gated to match the fix they verify.
    //
    // The valueChange returned by tryOverpayment satisfies
    //   valueChange = (newInterestDue - oldInterestDue) + untrackedInterest.
    // Using the loan-state identity v = p + i + m and the adjacent
    // `principal change agrees` assertion (dp = oldP - newP), this
    // rearranges into three independently-computable terms:
    //
    //   1. TVO change beyond what principal repayment alone explains:
    //        newTVO - (oldTVO - dp)
    //   2. Management fee released by re-amortization (positive when
    //      mfee decreased; zero when managementFeeRate == 0):
    //        oldMfee - newMfee
    //   3. The overpayment's penalty interest part (= untrackedInterest
    //      for the overpayment path; see computeOverpaymentComponents):
    //        trackedInterestPart()
    [[maybe_unused]] bool const fix320Enabled = rules.enabled(fixCleanup3_2_0);
    XRPL_ASSERT_IF(
        fix320Enabled,
        overpaymentComponents.trackedPrincipalDelta ==
            principalOutstandingProxy - newRoundedLoanState.principalOutstanding,
        "xrpl::detail::doOverpayment : principal change agrees");

    XRPL_ASSERT_IF(
        fix320Enabled,
        [&] {
            Number const tvoChange = newRoundedLoanState.valueOutstanding -
                (totalValueOutstandingProxy - overpaymentComponents.trackedPrincipalDelta);
            Number const managementFeeReleased =
                managementFeeOutstandingProxy - newRoundedLoanState.managementFeeDue;
            Number const interestPart = overpaymentComponents.trackedInterestPart();
            return loanPaymentParts.valueChange == tvoChange + managementFeeReleased + interestPart;
        }(),
        "xrpl::detail::doOverpayment : interest paid agrees");

    XRPL_ASSERT_IF(
        fix320Enabled,
        overpaymentComponents.trackedPrincipalDelta == loanPaymentParts.principalPaid,
        "xrpl::detail::doOverpayment : principal payment matches");

    // All validations passed, so update the proxy objects (which will
    // modify the actual Loan ledger object)
    totalValueOutstandingProxy = newRoundedLoanState.valueOutstanding;
    principalOutstandingProxy = newRoundedLoanState.principalOutstanding;
    managementFeeOutstandingProxy = newRoundedLoanState.managementFeeDue;
    periodicPaymentProxy = newLoanProperties.periodicPayment;

    return loanPaymentParts;
}

/* Computes the payment components for a late payment.
 *
 * A late payment is made after the grace period has expired and includes:
 * 1. All components of a regular periodic payment
 * 2. Late payment penalty interest (accrued since the due date)
 * 3. Late payment fee charged by the broker
 *
 * The late penalty interest increases the loan's total value (the borrower
 * owes more than scheduled), while the regular payment components follow
 * the normal amortization schedule.
 *
 * Implements equation (15) from XLS-66 spec, Section A-2 Equation Glossary
 */
std::expected<ExtendedPaymentComponents, TER>
computeLatePayment(
    Asset const& asset,
    ReadView const& view,
    SLE::ConstRef loan,
    ExtendedPaymentComponents const& periodic,
    STAmount const& amount,
    TenthBips16 managementFeeRate,
    Number const& principalRepaid,
    beast::Journal j)
{
    std::int32_t const nextDueDate = loan->at(sfNextPaymentDueDate);
    std::int32_t const loanScale = loan->at(sfLoanScale);

    // Check if the due date has passed. If not, reject the payment as
    // being too soon. Uses isPaymentLate() so this agrees with the
    // regular payment path on whether the loan is actually late at the
    // exact due date boundary (amendment-gated: Exclusive once
    // fixCleanup3_4_0 is enabled, Inclusive otherwise).
    if (!isPaymentLate(view, loan))
        return std::unexpected(tecTOO_SOON);

    // Calculate the penalty interest based on how long the payment is overdue.
    Number::RoundingMode const rounding = chargeRounding(view.rules());
    auto const latePaymentInterest = [&] {
        NumberRoundModeGuard const mg(chargeStepRounding(view.rules()));
        return loanLatePaymentInterest(
            loan->at(sfPrincipalOutstanding),
            principalRepaid,
            TenthBips32{loan->at(sfLateInterestRate)},
            view.parentCloseTime(),
            nextDueDate,
            loan->at(sfPaymentInterval));
    }();

    // Round the late interest and split it between the vault (net interest)
    // and the broker (management fee portion).
    //
    // Late interest grows with the time overdue and has no upper limit, so
    // rounding it to the asset throws once it is past the largest amount the
    // asset is able to hold. Pre-fixLendingProtocolV1_2 that is tefEXCEPTION.
    auto const lateInterestParts = computeIfRepresentable(view.rules(), [&] {
        return roundAndSplitInterest(
            view.rules(), asset, latePaymentInterest, managementFeeRate, loanScale, rounding);
    });
    if (!lateInterestParts)
    {
        // The payment is a valid amount of the asset, so it is below the late
        // interest and cannot cover the amount due.
        JLOG(j.warn()) << "Late loan payment amount is insufficient. Late interest "
                       << latePaymentInterest << " does not fit the asset, paid: " << amount;
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }
    auto const [roundedLateInterest, roundedLateManagementFee] = *lateInterestParts;

    XRPL_ASSERT(roundedLateInterest >= 0, "xrpl::detail::computeLatePayment : valid late interest");
    XRPL_ASSERT_PARTS(
        periodic.specialCase != PaymentSpecialCase::Extra,
        "xrpl::detail::computeLatePayment",
        "no extra parts to this payment");

    // Create the late payment components by copying the regular periodic
    // payment and adding the late penalties. We use a lambda to construct
    // this to keep the logic clear. This preserves all the other fields without
    // having to enumerate them.

    ExtendedPaymentComponents const late{
        periodic,
        // Untracked management fee includes:
        // 1. Regular service fee (from periodic.untrackedManagementFee)
        // 2. Late payment fee (fixed penalty)
        // 3. Management fee portion of late interest
        periodic.untrackedManagementFee + loan->at(sfLatePaymentFee) + roundedLateManagementFee,

        // Untracked interest includes:
        // 1. Any untracked interest from the regular payment (usually 0)
        // 2. Late penalty interest (increases loan value)
        // This positive value indicates the loan's value increased due
        // to the late payment.
        periodic.untrackedInterest + roundedLateInterest};

    // Check each late part; their sum can exceed 16 digits.
    XRPL_ASSERT_PARTS(
        isOnScaleGrid(asset, loan->at(sfLatePaymentFee), loanScale) &&
            isOnScaleGrid(asset, roundedLateManagementFee, loanScale) &&
            isOnScaleGrid(asset, roundedLateInterest, loanScale),
        "xrpl::detail::computeLatePayment",
        "late parts are rounded");

    // Check that the borrower provided enough funds to cover the late payment.
    // The late payment is more expensive than a regular payment due to the
    // penalties.
    if (amount < late.totalDue)
    {
        JLOG(j.warn()) << "Late loan payment amount is insufficient. Due: " << late.totalDue
                       << ", paid: " << amount;
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }

    return late;
}

/* Computes payment components for paying off a loan early (before final
 * payment).
 *
 * A full payment closes the loan immediately, paying off all outstanding
 * balances plus a prepayment penalty and any accrued interest since the last
 * payment. This is different from the final scheduled payment, which has no
 * prepayment penalty.
 *
 * The function calculates:
 * - Accrued interest since last payment (time-based)
 * - Prepayment penalty (percentage of remaining principal)
 * - Close payment fee (fixed fee for early closure)
 * - All remaining principal and outstanding fees
 *
 * The loan's value may increase or decrease depending on whether the prepayment
 * penalty exceeds the scheduled interest that would have been paid.
 *
 * Implements equation (26) from XLS-66 spec, Section A-2 Equation Glossary
 */
std::expected<ExtendedPaymentComponents, TER>
computeFullPayment(
    Asset const& asset,
    ReadView const& view,
    SLE::ConstRef loan,
    Number const& periodicRate,
    STAmount const& amount,
    TenthBips16 managementFeeRate,
    beast::Journal j)
{
    std::uint32_t const paymentRemaining = loan->at(sfPaymentRemaining);
    std::int32_t const loanScale = loan->at(sfLoanScale);

    // Full payment must be made before the final scheduled payment.
    if (paymentRemaining <= 1)
    {
        // If this is the last payment, it has to be a regular payment
        JLOG(j.warn()) << "Last payment cannot be a full payment.";
        return std::unexpected(tecKILLED);
    }

    // Calculate the theoretical principal based on the payment schedule.
    // This theoretical (unrounded) value is used to compute interest and
    // penalties accurately.
    Number const theoreticalPrincipalOutstanding = loanPrincipalFromPeriodicPayment(
        view.rules(), loan->at(sfPeriodicPayment), periodicRate, paymentRemaining);

    // Full payment interest includes both accrued interest (time since last
    // payment) and prepayment penalty (for closing early).
    auto const fullPaymentInterest = computeFullPaymentInterest(
        view.rules(),
        theoreticalPrincipalOutstanding,
        periodicRate,
        view.parentCloseTime(),
        loan->at(sfPaymentInterval),
        loan->at(sfPreviousPaymentDueDate),
        loan->at(sfStartDate),
        TenthBips32{loan->at(sfCloseInterestRate)});

    // Split the full payment interest into net interest (to vault) and management fee (to broker),
    // rounding it as computeFullPaymentInterest does, down without fixLendingProtocolV1_2.
    auto const [roundedFullInterest, roundedFullManagementFee] = roundAndSplitInterest(
        view.rules(),
        asset,
        fullPaymentInterest,
        managementFeeRate,
        loanScale,
        chargeRounding(view.rules(), Number::RoundingMode::Downward));

    LoanState const loanState = constructLoanState(loan);
    Number const principalOutstanding = loanState.principalOutstanding;
    Number const managementFeeOutstanding = loanState.managementFeeDue;
    Number const totalInterestOutstanding = loanState.interestDue;
    Number const closePaymentFee = roundToAsset(asset, loan->at(sfClosePaymentFee), loanScale);

    ExtendedPaymentComponents const full{
        PaymentComponents{
            // Pay off all tracked outstanding balances: principal, interest,
            // and fees.
            // This marks the loan as complete (final payment).
            .trackedValueDelta =
                principalOutstanding + totalInterestOutstanding + managementFeeOutstanding,
            .trackedPrincipalDelta = principalOutstanding,

            // All outstanding management fees are paid. This zeroes out the
            // tracked fee balance.
            .trackedManagementFeeDelta = managementFeeOutstanding,
            .specialCase = PaymentSpecialCase::Final,
        },

        // Untracked management fee includes:
        // 1. Close payment fee (fixed fee for early closure)
        // 2. Management fee on the full payment interest
        // 3. Minus the outstanding tracked fee (already accounted for above)
        // This can be negative because the outstanding fee is subtracted, but
        // it gets combined with trackedManagementFeeDelta in the final
        // accounting.
        closePaymentFee + roundedFullManagementFee - managementFeeOutstanding,

        // Value change represents the difference between what the loan was
        // expected to earn (totalInterestOutstanding) and what it actually
        // earns (roundedFullInterest with prepayment penalty).
        // - Positive: Prepayment penalty exceeds scheduled interest (loan value
        // increases)
        // - Negative: Prepayment penalty is less than scheduled interest (loan
        // value decreases)
        roundedFullInterest - totalInterestOutstanding,
    };

    // Check each full payment part; their sum can exceed 16 digits.
    XRPL_ASSERT_PARTS(
        isRounded(asset, loanState.valueOutstanding, loanScale) &&
            isRounded(asset, principalOutstanding, loanScale) &&
            isRounded(asset, managementFeeOutstanding, loanScale) &&
            isRounded(asset, roundedFullInterest, loanScale) &&
            isRounded(asset, roundedFullManagementFee, loanScale) &&
            isRounded(asset, closePaymentFee, loanScale),
        "xrpl::detail::computeFullPayment",
        "full parts are rounded");

    JLOG(j.trace()) << "computeFullPayment result: periodicRate: " << periodicRate
                    << ", paymentRemaining: " << paymentRemaining
                    << ", theoreticalPrincipalOutstanding: " << theoreticalPrincipalOutstanding
                    << ", fullPaymentInterest: " << fullPaymentInterest
                    << ", roundedFullInterest: " << roundedFullInterest
                    << ", roundedFullManagementFee: " << roundedFullManagementFee
                    << ", untrackedInterest: " << full.untrackedInterest;

    if (amount < full.totalDue)
    {
        // If the payment is less than the full payment amount, it's not
        // sufficient to be a full payment.
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }

    return full;
}

Number
PaymentComponents::trackedInterestPart() const
{
    return trackedValueDelta - (trackedPrincipalDelta + trackedManagementFeeDelta);
}

namespace {

/* Splits a regular, non-final payment under fixLendingProtocolV1_2.
 *
 * The value part brings TotalValueOutstanding down to the scheduled value with
 * one payment fewer, but never by more than the rounded periodic payment. The
 * principal part comes from the theoretical state rounded up, and interest is
 * the rest. The management fee left after the payment is the theoretical one,
 * rounded up while that leaves room for principal, else down. The fee part is
 * what fits next to the principal part; the rest stays owed.
 */
PaymentComponents
computeScheduledPaymentComponents(
    Rules const& rules,
    Asset const& asset,
    std::int32_t scale,
    LoanState const& current,
    Number const& periodicPayment,
    Number const& roundedPeriodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentRemaining,
    TenthBips16 managementFeeRate)
{
    XRPL_ASSERT_PARTS(
        paymentRemaining > 1,
        "xrpl::detail::computeScheduledPaymentComponents",
        "not the final payment");

    Number const valueAfter =
        scheduledValue(asset, periodicPayment, periodicRate, paymentRemaining - 1, scale);
    Number const scheduledPart =
        std::min(current.valueOutstanding - valueAfter, roundedPeriodicPayment);
    XRPL_ASSERT_PARTS(
        scheduledPart > beast::kZero,
        "xrpl::detail::computeScheduledPaymentComponents",
        "positive value part");
    // Defensive: Guard 4 keeps scheduledPart positive.
    Number const value = scheduledPart > beast::kZero
        ? scheduledPart
        : std::min(roundedPeriodicPayment, current.valueOutstanding);

    // LoanSet Guard 4 after this payment. A pre-amendment loan may exceed the upper bound;
    // the payment never grows that excess.
    XRPL_ASSERT_PARTS(
        (current.valueOutstanding - value > roundedPeriodicPayment * (paymentRemaining - 2) &&
         current.valueOutstanding - value - roundedPeriodicPayment * (paymentRemaining - 1) <=
             std::max(
                 kNumZero, current.valueOutstanding - roundedPeriodicPayment * paymentRemaining)),
        "xrpl::detail::computeScheduledPaymentComponents",
        "value within payment bounds");

    LoanState const target = computeTheoreticalLoanState(
        rules, periodicPayment, periodicRate, paymentRemaining - 1, managementFeeRate);
    Number const targetPrincipal =
        roundToAsset(asset, target.principalOutstanding, scale, Number::RoundingMode::Upward);
    // The management fee left after the payment rounds up, so the broker is not paid early, but
    // only while it stays below the value left: a fee that fills the value left would push the
    // last unit of principal into this payment and leave a loan with no principal and an
    // instalment still due.
    Number const targetManagementFee = [&] {
        Number const feeUp =
            roundToAsset(asset, target.managementFeeDue, scale, Number::RoundingMode::Upward);
        if (feeUp < current.valueOutstanding - value)
            return feeUp;
        return roundToAsset(asset, target.managementFeeDue, scale, Number::RoundingMode::Downward);
    }();

    Number const scheduledFee = std::max(
        kNumZero,
        std::min(
            {current.managementFeeDue - targetManagementFee, current.managementFeeDue, value}));
    // The principal part the schedule asks for next to the scheduled fee part. The floor keeps
    // interest outstanding non-negative.
    Number const scheduledPrincipal = [&] {
        Number const principalFloor = current.principalOutstanding +
            (current.managementFeeDue - scheduledFee) - (current.valueOutstanding - value);
        return std::min(
            std::max({kNumZero, principalFloor, current.principalOutstanding - targetPrincipal}),
            current.principalOutstanding);
    }();
    // The fee part only takes what is left after the scheduled principal, so the fee rate does not
    // raise PrincipalOutstanding. The fee not paid now stays in ManagementFeeOutstanding: later
    // instalments pay the fee owed above their target, and the final payment clears it. A default
    // or an early payoff does not collect it, and an overpayment can cut it. The vault's share is
    // never affected. This function only runs under fixLendingProtocolV1_2, so the change needs no
    // amendment check of its own.
    Number const managementFee =
        std::min(scheduledFee, std::max(kNumZero, value - scheduledPrincipal));
    // The cap (value - fee) keeps the interest part non-negative. A smaller fee part than the
    // scheduled one leaves the floor met: either the cap equals the scheduled principal, or the
    // fee part is 0 and the whole value is principal.
    Number const principal = std::min(scheduledPrincipal, value - managementFee);

    XRPL_ASSERT_PARTS(
        value - principal - managementFee <= current.interestDue,
        "xrpl::detail::computeScheduledPaymentComponents",
        "interest part not greater than outstanding");
    // A non-final instalment leaves some principal for the final one.
    XRPL_ASSERT_PARTS(
        principal < current.principalOutstanding,
        "xrpl::detail::computeScheduledPaymentComponents",
        "principal left after a non-final instalment");

    return PaymentComponents{
        .trackedValueDelta = value,
        .trackedPrincipalDelta = principal,
        .trackedManagementFeeDelta = managementFee,
    };
}

}  // namespace

/* Computes the breakdown of a regular periodic payment into principal,
 * interest, and management fee components.
 *
 * This function determines how a single scheduled payment should be split among
 * the three tracked loan components. The calculation accounts for accumulated
 * rounding errors. With fixLendingProtocolV1_2, regular payments use
 * computeScheduledPaymentComponents instead.
 *
 * The algorithm:
 * 1. Calculate what the loan state SHOULD be after this payment (target)
 * 2. Compare current state to target to get deltas
 * 3. Adjust deltas to handle rounding artifacts and edge cases
 * 4. Ensure deltas don't exceed available balances or payment amount
 *
 * Special handling for the final payment: all remaining balances are paid off
 * regardless of the periodic payment amount.
 *
 * Implements the pseudo-code function `compute_payment_due()`.
 */
PaymentComponents
computePaymentComponents(
    Rules const& rules,
    Asset const& asset,
    std::int32_t scale,
    Number const& totalValueOutstanding,
    Number const& principalOutstanding,
    Number const& managementFeeOutstanding,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentRemaining,
    TenthBips16 managementFeeRate)
{
    XRPL_ASSERT_PARTS(
        isRounded(asset, totalValueOutstanding, scale) &&
            isRounded(asset, principalOutstanding, scale) &&
            isRounded(asset, managementFeeOutstanding, scale),
        "xrpl::detail::computePaymentComponents",
        "Outstanding values are rounded");
    XRPL_ASSERT_PARTS(
        paymentRemaining > 0, "xrpl::detail::computePaymentComponents", "some payments remaining");

    auto const roundedPeriodicPayment = roundPeriodicPayment(asset, periodicPayment, scale);

    // Final payment: pay off everything remaining, ignoring the normal
    // periodic payment amount. This ensures the loan completes cleanly.
    if (paymentRemaining == 1 || totalValueOutstanding <= roundedPeriodicPayment)
    {
        // If there's only one payment left, we need to pay off each of the loan
        // parts.
        return PaymentComponents{
            .trackedValueDelta = totalValueOutstanding,
            .trackedPrincipalDelta = principalOutstanding,
            .trackedManagementFeeDelta = managementFeeOutstanding,
            .specialCase = PaymentSpecialCase::Final,
        };
    }

    if (rules.enabled(fixLendingProtocolV1_2))
    {
        return computeScheduledPaymentComponents(
            rules,
            asset,
            scale,
            constructLoanState(
                totalValueOutstanding, principalOutstanding, managementFeeOutstanding),
            periodicPayment,
            roundedPeriodicPayment,
            periodicRate,
            paymentRemaining,
            managementFeeRate);
    }

    // Calculate what the loan state SHOULD be after this payment (the target).
    // This is computed at full precision using the theoretical amortization.
    LoanState const trueTarget = computeTheoreticalLoanState(
        rules, periodicPayment, periodicRate, paymentRemaining - 1, managementFeeRate);

    // Round the target to the loan's scale to match how actual loan values
    // are stored. With fixCleanup3_2_0 enabled, principal is rounded upward
    // and interest downward so that at coarse scale principal sticks at the
    // floor (until the final payment clears it) while interest absorbs each
    // periodic payment. Without the amendment the pre-existing round-to-
    // nearest behavior is preserved (which can hit the "Partial principal
    // payment" assertion on degenerate integer-scale loans).
    bool const fixCleanup320Enabled = rules.enabled(fixCleanup3_2_0);
    Number::RoundingMode const principalRounding =
        fixCleanup320Enabled ? Number::RoundingMode::Upward : Number::getround();
    Number::RoundingMode const interestRounding =
        fixCleanup320Enabled ? Number::RoundingMode::Downward : Number::getround();
    LoanState const roundedTarget = LoanState{
        .valueOutstanding = roundToAsset(asset, trueTarget.valueOutstanding, scale),
        .principalOutstanding =
            roundToAsset(asset, trueTarget.principalOutstanding, scale, principalRounding),
        .interestDue = roundToAsset(asset, trueTarget.interestDue, scale, interestRounding),
        .managementFeeDue = roundToAsset(asset, trueTarget.managementFeeDue, scale),
    };

    // Get the current actual loan state from the ledger values
    LoanState const currentLedgerState =
        constructLoanState(totalValueOutstanding, principalOutstanding, managementFeeOutstanding);

    // The difference between current and target states gives us the payment
    // components. Any discrepancies from accumulated rounding are captured
    // here.

    LoanStateDeltas deltas = currentLedgerState - roundedTarget;

    // Rounding can occasionally produce negative deltas. Zero them out.
    deltas.nonNegative();

    XRPL_ASSERT_PARTS(
        deltas.principal <= currentLedgerState.principalOutstanding,
        "xrpl::detail::computePaymentComponents",
        "principal delta not greater than outstanding");

    // Cap each component to never exceed what's actually outstanding
    deltas.principal = std::min(deltas.principal, currentLedgerState.principalOutstanding);

    if (fixCleanup320Enabled)
    {
        XRPL_ASSERT_PARTS(
            deltas.interest <= currentLedgerState.interestDue,
            "xrpl::detail::computePaymentComponents",
            "interest due delta not greater than outstanding");
    }
    // Cap interest to both the outstanding amount AND what's left of the
    // periodic payment after principal is paid
    deltas.interest = std::min({
        deltas.interest,
        std::max(kNumZero, roundedPeriodicPayment - deltas.principal),
        currentLedgerState.interestDue,
    });

    XRPL_ASSERT_PARTS(
        deltas.managementFee <= currentLedgerState.managementFeeDue,
        "xrpl::detail::computePaymentComponents",
        "management fee due delta not greater than outstanding");

    // Cap management fee to both the outstanding amount AND what's left of the
    // periodic payment after principal and interest are paid
    deltas.managementFee = std::min({
        deltas.managementFee,
        roundedPeriodicPayment - (deltas.principal + deltas.interest),
        currentLedgerState.managementFeeDue,
    });

    // The shortage must never be negative, which indicates that the parts are
    // trying to take more than the whole payment. The excess can be positive,
    // which indicates that we're not going to take the whole payment amount,
    // but if so, it must be small.
    auto takeFrom = [](Number& component, Number& excess) {
        if (excess > beast::kZero)
        {
            auto const part = std::min(component, excess);
            component -= part;
            excess -= part;
        }
        XRPL_ASSERT_PARTS(
            excess >= beast::kZero,
            "xrpl::detail::computePaymentComponents",
            "excess non-negative");
    };
    // Helper to reduce deltas when they collectively exceed a limit.
    // Order matters: we prefer to reduce interest first (most flexible),
    // then management fee, then principal (least flexible).
    auto const addressExcess = [&takeFrom](LoanStateDeltas& deltas, Number& excess) {
        // This order is based on where errors are the least problematic
        takeFrom(deltas.interest, excess);
        takeFrom(deltas.managementFee, excess);
        takeFrom(deltas.principal, excess);
    };

    // Check if deltas exceed the total outstanding value. This should never
    // happen due to earlier caps, but handle it defensively.
    Number totalOverpayment = deltas.total() - currentLedgerState.valueOutstanding;

    if (totalOverpayment > beast::kZero)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::detail::computePaymentComponents : payment exceeded loan "
            "state");
        addressExcess(deltas, totalOverpayment);
        // LCOV_EXCL_STOP
    }

    // Check if deltas exceed the periodic payment amount. Reduce if needed.
    Number shortage = roundedPeriodicPayment - deltas.total();

    XRPL_ASSERT_PARTS(
        isRounded(asset, shortage, scale),
        "xrpl::detail::computePaymentComponents",
        "shortage is rounded");

    if (shortage < beast::kZero)
    {
        // Deltas exceed payment amount - reduce them proportionally
        Number excess = -shortage;
        addressExcess(deltas, excess);
        shortage = -excess;
    }

    // At this point, shortage >= 0 means we're paying less than the full
    // periodic payment (due to rounding or component caps).
    // shortage < 0 would mean we're trying to pay more than allowed (bug).
    XRPL_ASSERT_PARTS(
        shortage >= beast::kZero,
        "xrpl::detail::computePaymentComponents",
        "no shortage or excess");

    // Final validation that all components are valid
    XRPL_ASSERT_PARTS(
        deltas.total() == deltas.principal + deltas.interest + deltas.managementFee,
        "xrpl::detail::computePaymentComponents",
        "total value adds up");

    XRPL_ASSERT_PARTS(
        deltas.principal >= beast::kZero &&
            deltas.principal <= currentLedgerState.principalOutstanding,
        "xrpl::detail::computePaymentComponents",
        "valid principal result");
    XRPL_ASSERT_PARTS(
        deltas.interest >= beast::kZero && deltas.interest <= currentLedgerState.interestDue,
        "xrpl::detail::computePaymentComponents",
        "valid interest result");
    XRPL_ASSERT_PARTS(
        deltas.managementFee >= beast::kZero &&
            deltas.managementFee <= currentLedgerState.managementFeeDue,
        "xrpl::detail::computePaymentComponents",
        "valid fee result");

    // The three deltas can all be zero: at a coarse loan scale each rounded
    // target can land on the stored balance even though the true value moved.
    // The payment paths decide what to do with such a step.

    // Final safety clamp to ensure no value exceeds its outstanding balance
    return PaymentComponents{
        .trackedValueDelta =
            std::clamp(deltas.total(), kNumZero, currentLedgerState.valueOutstanding),
        .trackedPrincipalDelta =
            std::clamp(deltas.principal, kNumZero, currentLedgerState.principalOutstanding),
        .trackedManagementFeeDelta =
            std::clamp(deltas.managementFee, kNumZero, currentLedgerState.managementFeeDue),
    };
}

/* Thin overload of computePaymentComponents() that unwraps the tracked
 * fields directly from the Loan ledger object. `periodicRate` is derived
 * rather than stored, and `managementFeeRate` comes from the LoanBroker, not
 * the Loan, so both remain explicit parameters. Kept separate from the
 * value-based overload above, which is exercised directly by unit tests
 * against simulated (non-ledger) loan states.
 */
PaymentComponents
computePaymentComponents(
    Rules const& rules,
    Asset const& asset,
    SLE::Ref loan,
    Number const& periodicRate,
    TenthBips16 managementFeeRate)
{
    return computePaymentComponents(
        rules,
        asset,
        loan->at(sfLoanScale),
        loan->at(sfTotalValueOutstanding),
        loan->at(sfPrincipalOutstanding),
        loan->at(sfManagementFeeOutstanding),
        loan->at(sfPeriodicPayment),
        periodicRate,
        loan->at(sfPaymentRemaining),
        managementFeeRate);
}

/* Computes payment components for an overpayment scenario.
 *
 * An overpayment occurs when a borrower pays more than the scheduled periodic
 * payment amount. The overpayment is treated as extra principal reduction,
 * but incurs a fee and potentially a penalty interest charge.
 *
 * The calculation (Section 3.2.4.2.3 from XLS-66 spec):
 * 1. Calculate gross penalty interest on the overpayment amount
 * 2. Split the gross interest into net interest and management fee
 * 3. Calculate the penalty fee
 * 4. Determine the principal portion by subtracting the interest (gross) and
 * management fee from the overpayment amount
 *
 * Unlike regular payments which follow the amortization schedule, overpayments
 * apply to principal, reducing the loan balance and future interest costs.
 *
 * Equations (20), (21) and (22) from XLS-66 spec, Section A-2 Equation Glossary
 */
ExtendedPaymentComponents
computeOverpaymentComponents(
    Rules const& rules,
    Asset const& asset,
    int32_t const loanScale,
    Number const& overpayment,
    TenthBips32 const overpaymentInterestRate,
    TenthBips32 const overpaymentFeeRate,
    TenthBips16 const managementFeeRate)
{
    XRPL_ASSERT_IF(
        rules.enabled(fixCleanup3_2_0),
        overpayment > 0 && isRounded(asset, overpayment, loanScale),
        "xrpl::detail::computeOverpaymentComponents : valid overpayment "
        "amount");

    // The fee and the penalty interest are charges: computed at chargeStepRounding and rounded at
    // chargeRounding.
    Number::RoundingMode const rounding = chargeRounding(rules);
    auto const charge = [&](TenthBips32 rate) {
        NumberRoundModeGuard const mg(chargeStepRounding(rules));
        return tenthBipsOfValue(overpayment, rate);
    };

    // First, deduct the fixed overpayment fee from the total amount.
    // This reduces the effective payment that will be applied to the loan.
    // Equation (22) from XLS-66 spec, Section A-2 Equation Glossary
    Number const overpaymentFee =
        roundToAsset(asset, charge(overpaymentFeeRate), loanScale, rounding);

    // Calculate the penalty interest on the effective payment amount.
    // This interest doesn't follow the normal amortization schedule - it's
    // a one-time charge for paying early.
    // Equation (20) and (21) from XLS-66 spec, Section A-2 Equation Glossary
    auto const [roundedOverpaymentInterest, roundedOverpaymentManagementFee] =
        roundAndSplitInterest(
            rules, asset, charge(overpaymentInterestRate), managementFeeRate, loanScale, rounding);

    auto const result = detail::ExtendedPaymentComponents{
        // Build the payment components, after fees and penalty
        // interest are deducted, the remainder goes entirely to principal
        // reduction.
        detail::PaymentComponents{
            .trackedValueDelta = overpayment - overpaymentFee,
            .trackedPrincipalDelta = overpayment - roundedOverpaymentInterest -
                roundedOverpaymentManagementFee - overpaymentFee,
            .trackedManagementFeeDelta = roundedOverpaymentManagementFee,
            .specialCase = detail::PaymentSpecialCase::Extra,
        },
        // Untracked management fee is the fixed overpayment fee
        overpaymentFee,
        // Untracked interest is the penalty interest charged for  overpaying.
        // This is positive, representing a one-time cost, but it's typically
        // much smaller than the interest savings from reducing principal.
        // It is equal to the paymentComponents.trackedInterestPart()
        // but is kept separate for clarity.
        roundedOverpaymentInterest};
    XRPL_ASSERT_PARTS(
        result.trackedInterestPart() == roundedOverpaymentInterest,
        "xrpl::detail::computeOverpaymentComponents",
        "valid interest computation");
    return result;
}

/* Derives the two rate values every make*Payment() helper needs: the
 * broker's management fee rate, and the loan's periodic (per-payment-period)
 * interest rate.
 */
std::pair<TenthBips16, Number>
loanRatesFor(SLE::ConstRef loan, SLE::ConstRef brokerSle)
{
    TenthBips16 const managementFeeRate{brokerSle->at(sfManagementFeeRate)};
    TenthBips32 const interestRate{loan->at(sfInterestRate)};
    Number const periodicRate = loanPeriodicRate(interestRate, loan->at(sfPaymentInterval));
    XRPL_ASSERT(interestRate == 0 || periodicRate > 0, "xrpl::detail::loanRatesFor : valid rate");
    return {managementFeeRate, periodicRate};
}

/* Handles a full (early payoff) payment. Implements the "full payment"
 * branch of the make_payment function from the XLS-66 spec, Section
 * 3.2.4.4.
 */
std::expected<LoanPaymentParts, TER>
makeFullPayment(
    Asset const& asset,
    ApplyView const& view,
    SLE::Ref loan,
    SLE::ConstRef brokerSle,
    STAmount const& amount,
    beast::Journal j)
{
    auto const [managementFeeRate, periodicRate] = loanRatesFor(loan, brokerSle);

    auto const fullPaymentComponents =
        computeFullPayment(asset, view, loan, periodicRate, amount, managementFeeRate, j);

    // computeFullPayment only ever fails with a genuine error TER (never
    // tesSUCCESS), so there is no separate "no-op" outcome to handle here.
    if (fullPaymentComponents.has_value())
        return doPayment(*fullPaymentComponents, loan);
    return std::unexpected(fullPaymentComponents.error());
}

/* Handles a late payment (past due date, with the late-payment flag set).
 * Implements the "late payment" branch of the make_payment function from
 * the XLS-66 spec, Section 3.2.4.4.
 */
std::expected<LoanPaymentParts, TER>
makeLatePayment(
    Asset const& asset,
    ApplyView const& view,
    SLE::Ref loan,
    SLE::ConstRef brokerSle,
    STAmount const& amount,
    beast::Journal j)
{
    auto const [managementFeeRate, periodicRate] = loanRatesFor(loan, brokerSle);

    Number const serviceFee = loan->at(sfLoanServiceFee);
    ExtendedPaymentComponents const periodic{
        computePaymentComponents(view.rules(), asset, loan, periodicRate, managementFeeRate),
        serviceFee};
    XRPL_ASSERT_PARTS(
        periodic.trackedPrincipalDelta >= 0,
        "xrpl::detail::makeLatePayment",
        "regular payment valid principal");

    // fixLendingProtocolV1_2 on a FixedPrecision vault charges the principal left after this
    // payment for at most one interval. Otherwise the whole principal is charged for every
    // overdue second, as if this payment repaid all of it.
    auto const vaultSle = view.read(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)
        return std::unexpected(tefBAD_LEDGER);  // LCOV_EXCL_LINE
    Number const principalRepaid = fixLending12OnFixedPrecision(view.rules(), vaultSle)
        ? Number{periodic.trackedPrincipalDelta}
        : Number{loan->at(sfPrincipalOutstanding)};

    auto const latePaymentComponents = computeLatePayment(
        asset, view, loan, periodic, amount, managementFeeRate, principalRepaid, j);

    // computeLatePayment only ever fails with a genuine error TER (never
    // tesSUCCESS), so there is no separate "no-op" outcome to handle here.
    if (latePaymentComponents.has_value())
        return doPayment(*latePaymentComponents, loan);
    return std::unexpected(latePaymentComponents.error());
}

/* Handles regular scheduled payments, including an optional overpayment tail.
 * Implements the "regular" and "overpayment" branches of the make_payment
 * function from the XLS-66 spec, Section 3.2.4.4.
 */
std::expected<LoanPaymentParts, TER>
makeRegularPayment(
    Asset const& asset,
    ApplyView const& view,
    SLE::Ref loan,
    SLE::ConstRef brokerSle,
    STAmount const& amount,
    LoanPaymentType const paymentType,
    beast::Journal j)
{
    using namespace lending;

    bool const paymentSizeBounded = view.rules().enabled(fixLendingProtocolV1_2);

    XRPL_ASSERT_PARTS(
        paymentType == LoanPaymentType::Regular || paymentType == LoanPaymentType::Overpayment,
        "xrpl::detail::makeRegularPayment",
        "regular payment type");

    auto const [managementFeeRate, periodicRate] = loanRatesFor(loan, brokerSle);

    std::int32_t const loanScale = loan->at(sfLoanScale);
    Number const serviceFee = loan->at(sfLoanServiceFee);

    ExtendedPaymentComponents periodic{
        computePaymentComponents(view.rules(), asset, loan, periodicRate, managementFeeRate),
        serviceFee};
    XRPL_ASSERT_PARTS(
        periodic.trackedPrincipalDelta >= 0,
        "xrpl::detail::makeRegularPayment",
        "regular payment valid principal");

    // Keep a running total of the actual parts paid
    LoanPaymentParts totalParts;
    Number totalPaid = kNumZero;
    // Tracked parts, summed apart from the service fee, which can push a sum past 16 digits.
    // Used only by the Debug check against the Loan below.
    Number trackedPaid = kNumZero;
    Number trackedFeePaid = kNumZero;
    [[maybe_unused]] Number const valueBefore = loan->at(sfTotalValueOutstanding);
    [[maybe_unused]] Number const principalBefore = loan->at(sfPrincipalOutstanding);
    [[maybe_unused]] Number const managementFeeBefore = loan->at(sfManagementFeeOutstanding);
    std::size_t numPayments = 0;

    // Cached here (rather than re-looking up loan->at(sfPaymentRemaining) at each use) since it's
    // read multiple times below. It's a write-through proxy, so it still reflects doPayment's
    // mutations each iteration.
    auto const paymentRemainingProxy = loan->at(sfPaymentRemaining);

    while (paymentRemainingProxy > 0 && numPayments < kLoanMaximumPaymentsPerTransaction)
    {
        if (amount < totalPaid + periodic.totalDue)
            break;

        // fixLendingProtocolV1_2 bounds the payment size: stop before an installment whose total
        // passes the limit. The first is always paid. Round up, so a total just past the MPT
        // maximum is not rounded back down to it. The overpayment below has its own check against
        // the same limit.
        if (paymentSizeBounded && numPayments > 0)
        {
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            if (!fitsAtLoanScale(asset, totalPaid + periodic.totalDue, loanScale))
                break;
        }

        // Try to make more payments
        XRPL_ASSERT_PARTS(
            periodic.trackedPrincipalDelta >= 0,
            "xrpl::detail::makeRegularPayment",
            "payment pays non-negative principal");

        totalPaid += periodic.totalDue;
        trackedPaid += periodic.trackedValueDelta;
        trackedFeePaid += periodic.trackedManagementFeeDelta;
        // Check each fee part; their sum can exceed 16 digits (see trackedPaid).
        XRPL_ASSERT_PARTS(
            isRounded(asset, periodic.trackedManagementFeeDelta, loanScale) &&
                isRounded(asset, periodic.untrackedManagementFee, loanScale),
            "xrpl::detail::makeRegularPayment",
            "periodic fee paid is valid");
        totalParts += doPayment(periodic, loan);
        ++numPayments;

        XRPL_ASSERT_PARTS(
            (periodic.specialCase == PaymentSpecialCase::Final) == (paymentRemainingProxy == 0),
            "xrpl::detail::makeRegularPayment",
            "final payment is the final payment");

        // Don't compute the next payment if this was the last payment
        if (periodic.specialCase == PaymentSpecialCase::Final)
            break;

        periodic = ExtendedPaymentComponents{
            computePaymentComponents(view.rules(), asset, loan, periodicRate, managementFeeRate),
            serviceFee};
    }

    if (numPayments == 0)
    {
        JLOG(j.warn()) << "Regular loan payment amount is insufficient. Due: " << periodic.totalDue
                       << ", paid: " << amount;
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }

    // Tracked balances dropped by exactly the tracked parts paid (no untracked interest here).
    XRPL_ASSERT_PARTS(
        valueBefore - loan->at(sfTotalValueOutstanding) == trackedPaid &&
            principalBefore - loan->at(sfPrincipalOutstanding) == totalParts.principalPaid &&
            managementFeeBefore - loan->at(sfManagementFeeOutstanding) == trackedFeePaid &&
            totalParts.principalPaid + totalParts.interestPaid + trackedFeePaid == trackedPaid,
        "xrpl::detail::makeRegularPayment",
        "payment parts match the Loan");
    XRPL_ASSERT_PARTS(
        totalParts.valueChange == 0, "xrpl::detail::makeRegularPayment", "no value change");

    // -------------------------------------------------------------
    // overpayment handling
    //
    // If the "fixCleanup3_1_3" amendment is enabled, truncate "amount",
    // at the loan scale. If the raw value is used, the overpayment
    // amount could be meaningless dust. Trying to process such a small
    // amount will, at best, waste time when all the result values round
    // to zero. At worst, it can cause logical errors with tiny amounts
    // of interest that don't add up correctly.
    auto const roundedAmount = view.rules().enabled(fixCleanup3_1_3)
        ? roundToAsset(asset, amount, loanScale, Number::RoundingMode::TowardsZero)
        : amount;

    bool const overpaymentSupported =
        paymentType == LoanPaymentType::Overpayment && loan->isFlag(lsfLoanOverpayment);

    bool const overpaymentAllowed =   //
        paymentRemainingProxy > 0 &&  //
        totalPaid < roundedAmount &&  //
        numPayments < kLoanMaximumPaymentsPerTransaction;

    if (overpaymentSupported && overpaymentAllowed)
    {
        TenthBips32 const overpaymentInterestRate{loan->at(sfOverpaymentInterestRate)};
        TenthBips32 const overpaymentFeeRate{loan->at(sfOverpaymentFee)};

        // It shouldn't be possible for the overpayment to be greater than
        // totalValueOutstanding, because that would have been processed as
        // another normal payment. But cap it just in case.
        Number const overpaymentRaw =
            std::min(roundedAmount - totalPaid, *loan->at(sfTotalValueOutstanding));

        bool const fixEnabled = view.rules().enabled(fixCleanup3_2_0);
        Number const overpayment = fixEnabled
            ? roundToAsset(asset, overpaymentRaw, loanScale, Number::RoundingMode::Downward)
            : overpaymentRaw;

        // When the payment size is bounded, the overpayment must not take the total past the limit.
        // Round up, as in the loop above.
        bool fitsLimit = true;
        if (paymentSizeBounded)
        {
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            fitsLimit = fitsAtLoanScale(asset, totalPaid + overpayment, loanScale);
        }

        // Post-amendment, the rounded overpayment can be zero; pre-amendment
        // it's always positive given the surrounding guards.
        if ((!fixEnabled || overpayment > 0) && fitsLimit)
        {
            ExtendedPaymentComponents const overpaymentComponents = computeOverpaymentComponents(
                view.rules(),
                asset,
                loanScale,
                overpayment,
                overpaymentInterestRate,
                overpaymentFeeRate,
                managementFeeRate);

            // Don't process an overpayment if the whole amount (or more!)
            // gets eaten by fees and interest.
            if (overpaymentComponents.trackedPrincipalDelta > 0)
            {
                XRPL_ASSERT_PARTS(
                    overpaymentComponents.untrackedInterest >= beast::kZero,
                    "xrpl::detail::makeRegularPayment",
                    "overpayment penalty did not reduce value of loan");
                if (auto const overResult = doOverpayment(
                        view.rules(),
                        asset,
                        loanScale,
                        overpaymentComponents,
                        loan,
                        periodicRate,
                        managementFeeRate,
                        j))
                {
                    totalParts += *overResult;
                }
                else if (overResult.error())
                {
                    // error() will be the TER returned if a payment is not
                    // made. It will only evaluate to true if it's unsuccessful.
                    // Otherwise, tesSUCCESS means nothing was done, so
                    // continue.
                    return std::unexpected(overResult.error());
                }
            }
        }
    }

    // Check the final results are rounded, to double-check that the
    // intermediate steps were rounded.
    XRPL_ASSERT(
        isRounded(asset, totalParts.principalPaid, loanScale) &&
            totalParts.principalPaid >= beast::kZero,
        "xrpl::detail::makeRegularPayment : total principal paid is valid");
    XRPL_ASSERT(
        isRounded(asset, totalParts.interestPaid, loanScale) &&
            totalParts.interestPaid >= beast::kZero,
        "xrpl::detail::makeRegularPayment : total interest paid is valid");
    XRPL_ASSERT(
        isRounded(asset, totalParts.valueChange, loanScale),
        "xrpl::detail::makeRegularPayment : loan value change is valid");
    XRPL_ASSERT(
        totalParts.feePaid >= beast::kZero, "xrpl::detail::makeRegularPayment : fee paid is valid");
    return totalParts;
}

}  // namespace detail

detail::LoanStateDeltas
operator-(LoanState const& lhs, LoanState const& rhs)
{
    detail::LoanStateDeltas result{
        .principal = lhs.principalOutstanding - rhs.principalOutstanding,
        .interest = lhs.interestDue - rhs.interestDue,
        .managementFee = lhs.managementFeeDue - rhs.managementFeeDue,
    };

    return result;
}

LoanState
operator-(LoanState const& lhs, detail::LoanStateDeltas const& rhs)
{
    LoanState result{
        .valueOutstanding = lhs.valueOutstanding - rhs.total(),
        .principalOutstanding = lhs.principalOutstanding - rhs.principal,
        .interestDue = lhs.interestDue - rhs.interest,
        .managementFeeDue = lhs.managementFeeDue - rhs.managementFee,
    };

    return result;
}

LoanState
operator+(LoanState const& lhs, detail::LoanStateDeltas const& rhs)
{
    LoanState result{
        .valueOutstanding = lhs.valueOutstanding + rhs.total(),
        .principalOutstanding = lhs.principalOutstanding + rhs.principal,
        .interestDue = lhs.interestDue + rhs.interest,
        .managementFeeDue = lhs.managementFeeDue + rhs.managementFee,
    };

    return result;
}

TER
checkLoanGuards(
    Asset const& vaultAsset,
    Number const& principalRequested,
    bool expectInterest,
    std::uint32_t paymentTotal,
    LoanProperties const& properties,
    beast::Journal j)
{
    auto const totalInterestOutstanding =
        properties.loanState.valueOutstanding - principalRequested;
    // Guard 1: if there is no computed total interest over the life of the
    // loan for a non-zero interest rate, we cannot properly amortize the
    // loan
    if (expectInterest && totalInterestOutstanding <= 0)
    {
        // Unless this is a zero-interest loan, there must be some interest
        // due on the loan, even if it's (measurable) dust
        JLOG(j.warn()) << "Loan for " << principalRequested << " with interest has no interest due";
        return tecPRECISION_LOSS;
    }
    // Guard 1a: If there is any interest computed over the life of the
    // loan, for a zero interest rate, something went sideways.
    if (!expectInterest && totalInterestOutstanding > 0)
    {
        // LCOV_EXCL_START
        JLOG(j.warn()) << "Loan for " << principalRequested << " with no interest has interest due";
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // Guard 2: if the principal portion of the first periodic payment is
    // too small to be accurately represented with the given rounding mode,
    // raise an error
    if (properties.firstPaymentPrincipal <= 0)
    {
        // Check that some true (unrounded) principal is paid each period.
        // Since the first payment pays the least principal, if it's good,
        // they'll all be good. Note that the outstanding principal is
        // rounded, and may not change right away.
        JLOG(j.warn()) << "Loan is unable to pay principal.";
        return tecPRECISION_LOSS;
    }

    // Guard 3: If the periodic payment is so small that it can't even be
    // rounded to a representable value, then the loan can't be paid. Also,
    // avoids dividing by 0.
    auto const roundedPayment =
        roundPeriodicPayment(vaultAsset, properties.periodicPayment, properties.loanScale);
    if (roundedPayment == beast::kZero)
    {
        JLOG(j.warn()) << "Loan Periodic payment (" << properties.periodicPayment
                       << ") rounds to 0. ";
        return tecPRECISION_LOSS;
    }

    // Guard 4: if the rounded periodic payment is large enough that the
    // loan can't be amortized in the specified number of payments, raise an
    // error
    {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);

        if (std::int64_t const computedPayments{
                properties.loanState.valueOutstanding / roundedPayment,
            };
            computedPayments != paymentTotal)
        {
            JLOG(j.warn()) << "Loan Periodic payment (" << properties.periodicPayment
                           << ") rounding (" << roundedPayment << ") on a total value of "
                           << properties.loanState.valueOutstanding
                           << " can not complete the loan in the specified "
                              "number of payments ("
                           << computedPayments << " != " << paymentTotal << ")";
            return tecPRECISION_LOSS;
        }
    }
    return tesSUCCESS;
}

/*
 * This function calculates the full payment interest accrued since the last
 * payment, plus any prepayment penalty.
 *
 * Equations (27) and (28) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
computeFullPaymentInterest(
    Rules const& rules,
    Number const& theoreticalPrincipalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t paymentInterval,
    std::uint32_t prevPaymentDate,
    std::uint32_t startDate,
    TenthBips32 closeInterestRate)
{
    // Round every step down; computeFullPayment rounds the result up. The computed interest is
    // then never above the exact interest for these inputs. The theoretical principal is computed
    // before this guard and can be just above the exact one, so an exact whole unit can still be
    // charged one unit more. Operands are non-negative.
    NumberRoundModeGuard const mg(detail::chargeStepRounding(rules));

    auto const accruedInterest = detail::loanAccruedInterest(
        theoreticalPrincipalOutstanding,
        periodicRate,
        parentCloseTime,
        startDate,
        prevPaymentDate,
        paymentInterval);
    XRPL_ASSERT(
        accruedInterest >= 0,
        "xrpl::detail::computeFullPaymentInterest : valid accrued "
        "interest");

    // Equation (28) from XLS-66 spec, Section A-2 Equation Glossary
    auto const prepaymentPenalty = closeInterestRate == beast::kZero
        ? Number{}
        : tenthBipsOfValue(theoreticalPrincipalOutstanding, closeInterestRate);

    XRPL_ASSERT(
        prepaymentPenalty >= 0,
        "xrpl::detail::computeFullPaymentInterest : valid prepayment "
        "interest");

    // Part of equation (27) from XLS-66 spec, Section A-2 Equation Glossary
    return accruedInterest + prepaymentPenalty;
}

/* Calculates the theoretical loan state at maximum precision for a given point
 * in the amortization schedule.
 *
 * This function computes what the loan's outstanding balances should be based
 * on the periodic payment amount and number of payments remaining,
 * without considering any rounding that may have been applied to the actual
 * Loan object's state. This "theoretical" (unrounded) state is used as a target
 * for computing payment components and validating that the loan's tracked state
 * hasn't drifted too far from the theoretical values.
 *
 * The theoretical state serves several purposes:
 * 1. Computing the expected payment breakdown (principal, interest, fees)
 * 2. Detecting and correcting rounding errors that accumulate over time
 * 3. Validating that overpayments are calculated correctly
 * 4. Ensuring the loan will be fully paid off at the end of its term
 *
 * If paymentRemaining is 0, returns a fully zeroed-out LoanState,
 *       representing a completely paid-off loan.
 *
 * Implements the `calculate_true_loan_state` function from the XLS-66 spec
 * section 3.2.4.4 Transaction Pseudo-code
 */
LoanState
computeTheoreticalLoanState(
    Rules const& rules,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t const paymentRemaining,
    TenthBips32 const managementFeeRate)
{
    if (paymentRemaining == 0)
    {
        return LoanState{
            .valueOutstanding = 0,
            .principalOutstanding = 0,
            .interestDue = 0,
            .managementFeeDue = 0,
        };
    }

    // Equation (30) from XLS-66 spec, Section A-2 Equation Glossary
    Number const totalValueOutstanding = periodicPayment * paymentRemaining;

    Number const principalOutstanding = detail::loanPrincipalFromPeriodicPayment(
        rules, periodicPayment, periodicRate, paymentRemaining);

    // Equation (31) from XLS-66 spec, Section A-2 Equation Glossary
    Number const interestOutstandingGross = totalValueOutstanding - principalOutstanding;

    // Equation (32) from XLS-66 spec, Section A-2 Equation Glossary
    Number const managementFeeOutstanding =
        tenthBipsOfValue(interestOutstandingGross, managementFeeRate);

    // Equation (33) from XLS-66 spec, Section A-2 Equation Glossary
    Number const interestOutstandingNet = interestOutstandingGross - managementFeeOutstanding;

    return LoanState{
        .valueOutstanding = totalValueOutstanding,
        .principalOutstanding = principalOutstanding,
        .interestDue = interestOutstandingNet,
        .managementFeeDue = managementFeeOutstanding,
    };
};

/* Constructs a LoanState from rounded Loan ledger object values.
 *
 * This function creates a LoanState structure from the three tracked values
 * stored in a Loan ledger object. Unlike calculateTheoreticalLoanState(), which
 * computes theoretical unrounded values, this function works with values
 * that have already been rounded to the loan's scale.
 *
 * The key difference from calculateTheoreticalLoanState():
 * - calculateTheoreticalLoanState: Computes theoretical values at full
 * precision
 * - constructRoundedLoanState: Builds state from actual rounded ledger values
 *
 * The interestDue field is derived from the other three values rather than
 * stored directly, since it can be calculated as:
 *   interestDue = totalValueOutstanding - principalOutstanding -
 * managementFeeOutstanding
 *
 * This ensures consistency across the codebase and prevents copy-paste errors
 * when creating LoanState objects from Loan ledger data.
 */
LoanState
constructLoanState(
    Number const& totalValueOutstanding,
    Number const& principalOutstanding,
    Number const& managementFeeOutstanding)
{
    // This implementation is pretty trivial, but ensures the calculations
    // are consistent everywhere, and reduces copy/paste errors.
    return LoanState{
        .valueOutstanding = totalValueOutstanding,
        .principalOutstanding = principalOutstanding,
        .interestDue = totalValueOutstanding - principalOutstanding - managementFeeOutstanding,
        .managementFeeDue = managementFeeOutstanding,
    };
}

LoanState
constructLoanState(SLE::ConstRef loan)
{
    XRPL_ASSERT(loan && loan->getType() == ltLOAN, "xrpl::constructLoanState : valid loan SLE");

    return constructLoanState(
        loan->at(sfTotalValueOutstanding),
        loan->at(sfPrincipalOutstanding),
        loan->at(sfManagementFeeOutstanding));
}

/*
 * This function calculates the fee owed to the broker based on the asset,
 * value, and management fee rate.
 *
 * Equation (32) from XLS-66 spec, Section A-2 Equation Glossary
 */
Number
computeManagementFee(
    Rules const& rules,
    Asset const& asset,
    Number const& value,
    TenthBips32 managementFeeRate,
    std::int32_t scale)
{
    // fixLendingProtocolV1_2: round the product and quotient down. ToNearest can round the extra
    // digit up, which the final floor cannot undo.
    std::optional<NumberRoundModeGuard> guard;
    if (rules.enabled(fixLendingProtocolV1_2))
        guard.emplace(Number::RoundingMode::Downward);
    return roundToAsset(
        asset, tenthBipsOfValue(value, managementFeeRate), scale, Number::RoundingMode::Downward);
}

namespace {

// Only round up if there should be interest.
Number::RoundingMode
scheduledValueRounding(Number const& periodicRate)
{
    return periodicRate == 0 ? Number::RoundingMode::ToNearest : Number::RoundingMode::Upward;
}

// A new loan's value before rounding to the loan scale. Converting to STAmount
// already rounds an IOU to 16 significant digits and an XRP or MPT amount to a
// whole unit.
//
// fixLendingProtocolV1_2: A zero-interest loan is worth its exact principal.
// Previously, recomputing the value from the 19-digit rounded periodic payment
// could introduce a 1-unit rounding error, causing asset overflow, tecINTERNAL
// in checkLoanGuards, or negative interest. Legacy path kept for ledger replay.
STAmount
unroundedOriginationValue(
    Rules const& rules,
    Asset const& asset,
    Number const& principal,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining)
{
    NumberRoundModeGuard const mg(scheduledValueRounding(periodicRate));
    if (periodicRate == beast::kZero && rules.enabled(fixLendingProtocolV1_2))
        return STAmount{asset, principal};
    // Equation (30) from XLS-66 spec, Section A-2 Equation Glossary
    return STAmount{asset, periodicPayment * paymentsRemaining};
}

}  // namespace

Number
scheduledValue(
    Asset const& asset,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining,
    std::int32_t loanScale)
{
    // The guard must cover the product: Number rounds it to 19 digits in the
    // current mode.
    NumberRoundModeGuard const mg(scheduledValueRounding(periodicRate));
    // Equation (30) from XLS-66 spec, Section A-2 Equation Glossary
    return roundToAsset(asset, periodicPayment * paymentsRemaining, loanScale);
}

/*
 * Given the loan parameters, compute the derived properties of the loan.
 *
 * Pulls together several formulas from the XLS-66 spec, which are noted at each
 * step, plus the concepts from 3.2.4.3 Conceptual Loan Value. They are used for
 * to check some of the conditions in 3.2.1.5 Failure Conditions for the LoanSet
 * transaction.
 */
LoanProperties
computeLoanProperties(
    Rules const& rules,
    Asset const& asset,
    Number const& principalOutstanding,
    TenthBips32 interestRate,
    std::uint32_t paymentInterval,
    std::uint32_t paymentsRemaining,
    TenthBips32 managementFeeRate,
    std::int32_t minimumScale)
{
    auto const periodicRate = loanPeriodicRate(interestRate, paymentInterval);
    XRPL_ASSERT(interestRate == 0 || periodicRate > 0, "xrpl::computeLoanProperties : valid rate");
    return computeLoanProperties(
        rules,
        asset,
        principalOutstanding,
        periodicRate,
        paymentsRemaining,
        managementFeeRate,
        minimumScale);
}

/*
 * Given the loan parameters, compute the derived properties of the loan.
 *
 * Pulls together several formulas from the XLS-66 spec, which are noted at each
 * step, plus the concepts from 3.2.4.3 Conceptual Loan Value. They are used for
 * to check some of the conditions in 3.2.1.5 Failure Conditions for the LoanSet
 * transaction.
 */
LoanProperties
computeLoanProperties(
    Rules const& rules,
    Asset const& asset,
    Number const& principalOutstanding,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining,
    TenthBips32 managementFeeRate,
    std::int32_t minimumScale)
{
    auto const periodicPayment =
        detail::loanPeriodicPayment(rules, principalOutstanding, periodicRate, paymentsRemaining);

    // Use STAmount's internal rounding instead of roundToAsset, because
    // we're going to use this result to determine the scale for all the
    // other rounding.
    STAmount const unroundedValue = unroundedOriginationValue(
        rules, asset, principalOutstanding, periodicPayment, periodicRate, paymentsRemaining);

    // Base the loan scale on the total value, since that's going to be
    // the biggest number involved (barring unusual parameters for late,
    // full, or over payments)
    auto const loanScale = std::max(minimumScale, unroundedValue.exponent());
    XRPL_ASSERT_PARTS(
        (unroundedValue.integral() && loanScale == 0) ||
            (!unroundedValue.integral() &&
             loanScale >= static_cast<Number>(unroundedValue).exponent()),
        "xrpl::computeLoanProperties",
        "loanScale value fits expectations");

    // Since we just figured out the loan scale, we haven't been able to
    // validate that the principal fits in it, so to allow this function to
    // succeed, round it here, and let the caller do the validation.
    auto const roundedPrincipalOutstanding =
        roundToAsset(asset, principalOutstanding, loanScale, Number::RoundingMode::ToNearest);

    // We may need to truncate the total value because of the minimum scale
    auto const totalValueOutstanding =
        roundToAsset(asset, unroundedValue, loanScale, scheduledValueRounding(periodicRate));

    // Equation (31) from XLS-66 spec, Section A-2 Equation Glossary
    auto const totalInterestOutstanding = totalValueOutstanding - roundedPrincipalOutstanding;
    auto const feeOwedToBroker =
        computeManagementFee(rules, asset, totalInterestOutstanding, managementFeeRate, loanScale);

    // Compute the principal part of the first payment. This is needed
    // because the principal part may be rounded down to zero, which
    // would prevent the principal from ever being paid down.
    // It is the theoretical principal before the first payment less the one
    // after it. The unrounded principal part needs to be large enough to
    // affect the principal. What to do if not is left to the caller
    auto const firstPaymentPrincipal =
        detail::loanPrincipalFromPeriodicPayment(
            rules, periodicPayment, periodicRate, paymentsRemaining) -
        detail::loanPrincipalFromPeriodicPayment(
            rules, periodicPayment, periodicRate, paymentsRemaining - 1);

    return LoanProperties{
        .periodicPayment = periodicPayment,
        .loanState =
            constructLoanState(totalValueOutstanding, roundedPrincipalOutstanding, feeOwedToBroker),
        .loanScale = loanScale,
        .firstPaymentPrincipal = firstPaymentPrincipal,
    };
}

/*
 * This is the main function to make a loan payment.
 * This function handles regular, late, full, and overpayments.
 * It is an implementation of the make_payment function from the XLS-66
 * spec. Section 3.2.4.4
 */
std::expected<LoanPaymentParts, TER>
loanMakePayment(
    Asset const& asset,
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef brokerSle,
    STAmount const& amount,
    LoanPaymentType const paymentType,
    beast::Journal j)
{
    if (loan->at(sfPaymentRemaining) == 0 || loan->at(sfPrincipalOutstanding) == 0)
    {
        // Loan complete this is already checked in LoanPay::preclaim()
        // LCOV_EXCL_START
        JLOG(j.warn()) << "Loan is already paid off.";
        return std::unexpected(tecKILLED);
        // LCOV_EXCL_STOP
    }

    // Next payment due date must be set unless the loan is complete
    auto const nextDueDateProxy = loan->at(sfNextPaymentDueDate);
    if (*nextDueDateProxy == 0)
    {
        JLOG(j.warn()) << "Loan next payment due date is not set.";
        return std::unexpected(tecINTERNAL);
    }

    XRPL_ASSERT(
        *loan->at(sfTotalValueOutstanding) > 0, "xrpl::loanMakePayment : valid total value");

    view.update(loan);

    // -------------------------------------------------------------
    // A late payment not flagged as late overrides all other options.
    if (paymentType != LoanPaymentType::Late && isPaymentLate(view, loan))
    {
        // If the payment is late, and the late flag was not set, it's not
        // valid
        JLOG(j.warn()) << "Loan payment is overdue. Use the tfLoanLatePayment transaction flag to "
                          "make a late payment. Loan was created on "
                       << loan->at(sfStartDate) << ", prev payment due date is "
                       << loan->at(sfPreviousPaymentDueDate) << ", next payment due date is "
                       << nextDueDateProxy << ", ledger time is "
                       << view.parentCloseTime().time_since_epoch().count();
        return std::unexpected(tecEXPIRED);
    }

    switch (paymentType)
    {
        case LoanPaymentType::Full:
            return detail::makeFullPayment(asset, view, loan, brokerSle, amount, j);
        case LoanPaymentType::Late:
            return detail::makeLatePayment(asset, view, loan, brokerSle, amount, j);
        case LoanPaymentType::Regular:
        case LoanPaymentType::Overpayment:
            return detail::makeRegularPayment(asset, view, loan, brokerSle, amount, paymentType, j);
    }

    // LCOV_EXCL_START
    UNREACHABLE("xrpl::loanMakePayment : invalid payment type");
    return std::unexpected(tecINTERNAL);
    // LCOV_EXCL_STOP
}
}  // namespace xrpl
