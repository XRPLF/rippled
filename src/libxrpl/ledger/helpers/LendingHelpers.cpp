#include <xrpl/ledger/helpers/LendingHelpers.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STCurrency.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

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
checkOptionalBrokerCoverInflow(SLE::ConstRef vault, SLE::ConstRef broker, STAmount const& amount)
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
    // Keep this explicit even though the Open-limit capacity check below rejects
    // every coarsening transition too. The protocol defines both conditions
    // independently.
    if (detail::getPosteriorBrokerCoverScale(vault, broker, rounded) != baseScale)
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

    // A Loan can't outlive its LoanBroker (LoanBrokerDelete's preclaim
    // rejects deletion while DebtTotal != 0), and a LoanBroker can't outlive
    // its Vault (VaultDelete's preclaim has the equivalent guard) -- so these
    // two lookups are structurally guaranteed to succeed here.
    auto const brokerSle = view.read(keylet::loanBroker(loanSle->at(sfLoanBrokerID)));
    if (!brokerSle)
        return std::nullopt;  // LCOV_EXCL_LINE

    auto const vaultSle = view.read(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)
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

[[nodiscard]] bool
isPaymentLate(ReadView const& view, SLE::ConstRef loanSle)
{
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

namespace continuous_accrual {

/*
 * Under continuous accrual the vault has recognized the interest the loan's
 * sfAccruedInterest records and not yet been paid, so the paper loss is the
 * principal plus that interest. Neither of the other two formulas gives it:
 * cash basis books principal alone and leaves recognized interest inside NAV,
 * while Legacy books the loan's whole remaining interest, which was never
 * recognized.
 *
 * An impaired loan earns nothing, so its sfAccruedInterest does not move while
 * it is impaired and the amount booked on impair is the amount reversed on
 * unimpair. It is rounded down at the loan's scale, which never changes.
 */
Number
loanVaultExposure(SLE::ConstRef vaultSle, SLE::ConstRef loanSle)
{
    Asset const vaultAsset = vaultSle->at(sfAsset);
    Number const recognized = roundToAsset(
        vaultAsset,
        loanSle->at(sfAccruedInterest),
        loanSle->at(sfLoanScale),
        Number::RoundingMode::Downward);

    return Number{loanSle->at(sfPrincipalOutstanding)} + recognized;
}

}  // namespace continuous_accrual

void
accrueLoan(ReadView const& view, SLE::Ref loanSle, SLE::ConstRef brokerSle, SLE::Ref vaultSle)
{
    auto const now = view.parentCloseTime().time_since_epoch().count();
    std::uint32_t const stamped = loanSle->at(sfLastAccrualTime);
    loanSle->at(sfLastAccrualTime) = now;
    if (loanSle->isFlag(lsfLoanImpaired) || now <= stamped)
        return;

    Number const rate = loanAccrualRate(loanSle, brokerSle);
    vaultSle->at(sfAccrualAnchor) += rate * Number{now - stamped};

    Number const accrued = loanSle->at(sfAccruedInterest);
    Number const room = loanInterestOutstanding(loanSle) - accrued;
    if (room <= Number{})
        return;
    Number const earned = rate * Number{now - stamped};
    Asset const asset = vaultSle->at(sfAsset);
    Number const credited = roundToAsset(
        asset,
        earned < room ? earned : room,
        loanSle->at(sfLoanScale),
        Number::RoundingMode::Downward);
    if (credited <= Number{})
        return;

    loanSle->at(sfAccruedInterest) = accrued + credited;
    auto unearned = vaultSle->at(sfUnearnedInterest);
    unearned = *unearned > credited ? *unearned - credited : Number{};

    // Land sfAssetsTotal on its grid, so nothing later rounds it again.
    Number const total = vaultSle->at(sfAssetsTotal);
    NumberRoundModeGuard const guard(Number::RoundingMode::Downward);
    vaultSle->at(sfAssetsTotal) = Number{STAmount{asset, total + credited}};
}

void
adjustAccrualRate(ReadView const& view, SLE::Ref vaultSle, Number const& delta)
{
    auto const now = view.parentCloseTime().time_since_epoch().count();
    Number const rate = Number{vaultSle->at(sfAccrualRate)} + delta;
    if (rate <= Number{})
    {
        vaultSle->at(sfAccrualRate) = Number{};
        vaultSle->at(sfAccrualAnchor) = Number{};
        return;
    }
    vaultSle->at(sfAccrualRate) = rate;
    vaultSle->at(sfAccrualAnchor) += delta * Number{now};
}

Number
loanVaultExposure(SLE::ConstRef vaultSle, SLE::ConstRef loanSle)
{
    if (getAccountingMethod(vaultSle) == kVaultAccountingAccrual)
        return continuous_accrual::loanVaultExposure(vaultSle, loanSle);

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
        Number const raisedRateMinusOne =
            computePowerMinusOneHybrid(periodicRate, paymentsRemaining);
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
    Asset const& asset,
    Number const& interest,
    TenthBips16 managementFeeRate,
    std::int32_t loanScale)
{
    auto const fee = computeManagementFee(asset, interest, managementFeeRate, loanScale);

    return std::make_pair(interest - fee, fee);
}

/* Rounds a raw (unrounded) interest amount to the loan's scale, then splits
 * the rounded amount into net interest (to the vault) and management fee (to
 * the broker).
 *
 * This is the common "round then split" step shared by late payment, full
 * payment, and overpayment interest calculations.
 */
std::pair<Number, Number>
roundAndSplitInterest(
    Asset const& asset,
    Number const& rawInterest,
    TenthBips16 managementFeeRate,
    std::int32_t loanScale,
    Number::RoundingMode mode = Number::getround())
{
    auto const interest = roundToAsset(asset, rawInterest, loanScale, mode);
    return computeInterestAndFeeParts(asset, interest, managementFeeRate, loanScale);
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
 * The function preserves accumulated rounding errors across the re-amortization
 * to ensure the loan state remains consistent with its payment history.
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

    // Calculate the accumulated rounding errors. These need to be preserved
    // across the re-amortization to maintain consistency with the loan's
    // payment history. Without preserving these errors, the loan could end
    // up with a different total value than what the borrower has actually paid.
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

    // Calculate what the new loan state should be with the new periodic payment,
    // including the preserved rounding errors.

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

    JLOG(j.debug()) << "new theoretical value: " << newTheoreticalState.valueOutstanding
                    << ", principal: " << newTheoreticalState.principalOutstanding
                    << ", interest gross: " << newTheoreticalState.interestOutstanding();

    // Update the loan state variables with the new values that include the
    // preserved rounding errors. This ensures the loan's tracked state remains
    // consistent with its payment history.
    auto const principalOutstanding = std::clamp(
        roundToAsset(
            asset,
            newTheoreticalState.principalOutstanding,
            loanScale,
            Number::RoundingMode::Upward),
        kNumZero,
        roundedOldState.principalOutstanding);
    auto const totalValueOutstanding = std::clamp(
        roundToAsset(
            asset,
            principalOutstanding + newTheoreticalState.interestOutstanding(),
            loanScale,
            Number::RoundingMode::Upward),
        kNumZero,
        roundedOldState.valueOutstanding);
    auto const managementFeeOutstanding = std::clamp(
        roundToAsset(asset, newTheoreticalState.managementFeeDue, loanScale),
        kNumZero,
        roundedOldState.managementFeeDue);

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
        JLOG(j.warn()) << "Principal overpayment would cause the loan to be in "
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
        JLOG(j.warn()) << "Principal overpayment would increase the value of "
                          "the loan. Ignore the overpayment";
        return std::unexpected(tesSUCCESS);
    }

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
 * The caller compares the payment amount against the returned totalDue.
 *
 * Implements equation (15) from XLS-66 spec, Section A-2 Equation Glossary
 */
std::expected<ExtendedPaymentComponents, TER>
computeLatePayment(
    Asset const& asset,
    ReadView const& view,
    SLE::ConstRef loan,
    ExtendedPaymentComponents const& periodic,
    TenthBips16 managementFeeRate)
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
    auto const latePaymentInterest = loanLatePaymentInterest(
        loan->at(sfPrincipalOutstanding),
        TenthBips32{loan->at(sfLateInterestRate)},
        view.parentCloseTime(),
        nextDueDate);

    // Round the late interest and split it between the vault (net interest)
    // and the broker (management fee portion).
    auto const [roundedLateInterest, roundedLateManagementFee] =
        roundAndSplitInterest(asset, latePaymentInterest, managementFeeRate, loanScale);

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

    XRPL_ASSERT_PARTS(
        isRounded(asset, late.totalDue, loanScale),
        "xrpl::detail::computeLatePayment",
        "total due is rounded");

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
 * The close interest rate and close payment fee are parameters so a settlement
 * at close terms 0 shares this computation; allowFinalPeriod skips the refusal
 * at one payment remaining or fewer. The caller compares the payment amount
 * against the returned totalDue.
 *
 * Implements equation (26) from XLS-66 spec, Section A-2 Equation Glossary
 */
std::expected<ExtendedPaymentComponents, TER>
computeFullPayment(
    Asset const& asset,
    ReadView const& view,
    SLE::ConstRef loan,
    Number const& periodicRate,
    TenthBips16 managementFeeRate,
    TenthBips32 closeInterestRate,
    Number const& closePaymentFee,
    bool allowFinalPeriod,
    beast::Journal j)
{
    std::uint32_t const paymentRemaining = loan->at(sfPaymentRemaining);
    std::int32_t const loanScale = loan->at(sfLoanScale);

    // Full payment must be made before the final scheduled payment.
    if (paymentRemaining <= 1 && !allowFinalPeriod)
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
        theoreticalPrincipalOutstanding,
        periodicRate,
        view.parentCloseTime(),
        loan->at(sfPaymentInterval),
        loan->at(sfPreviousPaymentDueDate),
        loan->at(sfStartDate),
        closeInterestRate);

    // Split the full payment interest into net interest (to vault) and management fee (to broker),
    // applying proper rounding.
    auto const [roundedFullInterest, roundedFullManagementFee] = roundAndSplitInterest(
        asset, fullPaymentInterest, managementFeeRate, loanScale, Number::RoundingMode::Downward);

    LoanState const loanState = constructLoanState(loan);
    Number const principalOutstanding = loanState.principalOutstanding;
    Number const managementFeeOutstanding = loanState.managementFeeDue;
    Number const totalInterestOutstanding = loanState.interestDue;
    Number const roundedClosePaymentFee = roundToAsset(asset, closePaymentFee, loanScale);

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
        roundedClosePaymentFee + roundedFullManagementFee - managementFeeOutstanding,

        // Value change represents the difference between what the loan was
        // expected to earn (totalInterestOutstanding) and what it actually
        // earns (roundedFullInterest with prepayment penalty).
        // - Positive: Prepayment penalty exceeds scheduled interest (loan value
        // increases)
        // - Negative: Prepayment penalty is less than scheduled interest (loan
        // value decreases)
        roundedFullInterest - totalInterestOutstanding,
    };

    XRPL_ASSERT_PARTS(
        isRounded(asset, full.totalDue, loanScale),
        "xrpl::detail::computeFullPayment",
        "total due is rounded");

    JLOG(j.trace()) << "computeFullPayment result: periodicRate: " << periodicRate
                    << ", paymentRemaining: " << paymentRemaining
                    << ", theoreticalPrincipalOutstanding: " << theoreticalPrincipalOutstanding
                    << ", fullPaymentInterest: " << fullPaymentInterest
                    << ", roundedFullInterest: " << roundedFullInterest
                    << ", roundedFullManagementFee: " << roundedFullManagementFee
                    << ", untrackedInterest: " << full.untrackedInterest;

    return full;
}

Number
PaymentComponents::trackedInterestPart() const
{
    return trackedValueDelta - (trackedPrincipalDelta + trackedManagementFeeDelta);
}

/* Computes the breakdown of a regular periodic payment into principal,
 * interest, and management fee components.
 *
 * This function determines how a single scheduled payment should be split among
 * the three tracked loan components. The calculation accounts for accumulated
 * rounding errors.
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

    XRPL_ASSERT_PARTS(
        deltas.principal + deltas.interest + deltas.managementFee > beast::kZero,
        "xrpl::detail::computePaymentComponents",
        "payment parts add to payment");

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

    // First, deduct the fixed overpayment fee from the total amount.
    // This reduces the effective payment that will be applied to the loan.
    // Equation (22) from XLS-66 spec, Section A-2 Equation Glossary
    Number const overpaymentFee =
        roundToAsset(asset, tenthBipsOfValue(overpayment, overpaymentFeeRate), loanScale);

    // Calculate the penalty interest on the effective payment amount.
    // This interest doesn't follow the normal amortization schedule - it's
    // a one-time charge for paying early.
    // Equation (20) and (21) from XLS-66 spec, Section A-2 Equation Glossary
    auto const [roundedOverpaymentInterest, roundedOverpaymentManagementFee] =
        roundAndSplitInterest(
            asset,
            tenthBipsOfValue(overpayment, overpaymentInterestRate),
            managementFeeRate,
            loanScale);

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

    auto const fullPaymentComponents = computeFullPayment(
        asset,
        view,
        loan,
        periodicRate,
        managementFeeRate,
        TenthBips32{loan->at(sfCloseInterestRate)},
        loan->at(sfClosePaymentFee),
        false,
        j);

    // computeFullPayment only ever fails with a genuine error TER (never
    // tesSUCCESS), so there is no separate "no-op" outcome to handle here.
    if (!fullPaymentComponents.has_value())
        return std::unexpected(fullPaymentComponents.error());

    // An amount below the full payment amount is not a full payment.
    if (amount < fullPaymentComponents->totalDue)
        return std::unexpected(tecINSUFFICIENT_PAYMENT);

    return doPayment(*fullPaymentComponents, loan);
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

    auto const latePaymentComponents =
        computeLatePayment(asset, view, loan, periodic, managementFeeRate);

    // computeLatePayment only ever fails with a genuine error TER (never
    // tesSUCCESS), so there is no separate "no-op" outcome to handle here.
    if (!latePaymentComponents.has_value())
        return std::unexpected(latePaymentComponents.error());

    // The late payment is more expensive than a regular payment due to the
    // penalties; an amount below it is not a late payment.
    if (amount < latePaymentComponents->totalDue)
    {
        JLOG(j.warn()) << "Late loan payment amount is insufficient. Due: "
                       << latePaymentComponents->totalDue << ", paid: " << amount;
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }

    return doPayment(*latePaymentComponents, loan);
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
    std::size_t numPayments = 0;

    // Cached here (rather than re-looking up loan->at(sfPaymentRemaining) at each use) since it's
    // read multiple times below. It's a write-through proxy, so it still reflects doPayment's
    // mutations each iteration.
    auto const paymentRemainingProxy = loan->at(sfPaymentRemaining);

    while ((amount >= (totalPaid + periodic.totalDue)) && paymentRemainingProxy > 0 &&
           numPayments < kLoanMaximumPaymentsPerTransaction)
    {
        // Try to make more payments
        XRPL_ASSERT_PARTS(
            periodic.trackedPrincipalDelta >= 0,
            "xrpl::detail::makeRegularPayment",
            "payment pays non-negative principal");

        totalPaid += periodic.totalDue;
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

    XRPL_ASSERT_PARTS(
        totalParts.principalPaid + totalParts.interestPaid + totalParts.feePaid == totalPaid,
        "xrpl::detail::makeRegularPayment",
        "payment parts add up");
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

        // Post-amendment, the rounded overpayment can be zero; pre-amendment
        // it's always positive given the surrounding guards.
        if (!fixEnabled || overpayment > 0)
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
        isRounded(asset, totalParts.feePaid, loanScale) && totalParts.feePaid >= beast::kZero,
        "xrpl::detail::makeRegularPayment : fee paid is valid");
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
    Number const& theoreticalPrincipalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t paymentInterval,
    std::uint32_t prevPaymentDate,
    std::uint32_t startDate,
    TenthBips32 closeInterestRate)
{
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
    Asset const& asset,
    Number const& value,
    TenthBips32 managementFeeRate,
    std::int32_t scale)
{
    return roundToAsset(
        asset, tenthBipsOfValue(value, managementFeeRate), scale, Number::RoundingMode::Downward);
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

    auto const [totalValueOutstanding, loanScale] = [&] {
        // only round up if there should be interest
        NumberRoundModeGuard const mg(
            periodicRate == 0 ? Number::RoundingMode::ToNearest : Number::RoundingMode::Upward);
        // Use STAmount's internal rounding instead of roundToAsset, because
        // we're going to use this result to determine the scale for all the
        // other rounding.

        // Equation (30) from XLS-66 spec, Section A-2 Equation Glossary
        STAmount amount{asset, periodicPayment * paymentsRemaining};

        // Base the loan scale on the total value, since that's going to be
        // the biggest number involved (barring unusual parameters for late,
        // full, or over payments)
        auto const loanScale = std::max(minimumScale, amount.exponent());
        XRPL_ASSERT_PARTS(
            (amount.integral() && loanScale == 0) ||
                (!amount.integral() && loanScale >= static_cast<Number>(amount).exponent()),
            "xrpl::computeLoanProperties",
            "loanScale value fits expectations");

        // We may need to truncate the total value because of the minimum
        // scale
        amount = roundToAsset(asset, amount, loanScale);

        return std::make_pair(amount, loanScale);
    }();

    // Since we just figured out the loan scale, we haven't been able to
    // validate that the principal fits in it, so to allow this function to
    // succeed, round it here, and let the caller do the validation.
    auto const roundedPrincipalOutstanding =
        roundToAsset(asset, principalOutstanding, loanScale, Number::RoundingMode::ToNearest);

    // Equation (31) from XLS-66 spec, Section A-2 Equation Glossary
    auto const totalInterestOutstanding = totalValueOutstanding - roundedPrincipalOutstanding;
    auto const feeOwedToBroker =
        computeManagementFee(asset, totalInterestOutstanding, managementFeeRate, loanScale);

    // Compute the principal part of the first payment. This is needed
    // because the principal part may be rounded down to zero, which
    // would prevent the principal from ever being paid down.
    auto const firstPaymentPrincipal = [&] {
        // Compute the parts for the first payment. Ensure that the
        // principal payment will actually change the principal.
        auto const startingState = computeTheoreticalLoanState(
            rules, periodicPayment, periodicRate, paymentsRemaining, managementFeeRate);

        auto const firstPaymentState = computeTheoreticalLoanState(
            rules, periodicPayment, periodicRate, paymentsRemaining - 1, managementFeeRate);

        // The unrounded principal part needs to be large enough to affect
        // the principal. What to do if not is left to the caller
        return startingState.principalOutstanding - firstPaymentState.principalOutstanding;
    }();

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

namespace {

// The factor turning an Oracle quote in whole units into vault-asset Number units per collateral
// Number unit: an XRP amount reads as drops.
Number
oracleUnitScale(Asset const& collateralAsset, Asset const& vaultAsset)
{
    Number const dropsPerXrp{kDropsPerXrp.drops()};
    if (isXRP(collateralAsset))
        return Number{1} / dropsPerXrp;
    if (isXRP(vaultAsset))
        return dropsPerXrp;
    return Number{1};
}

}  // namespace

/* Collects one quote per listed Oracle: the PriceData entry for the pair that
 * carries an AssetPrice above 0, from an Oracle whose Unix-epoch
 * sfLastUpdateTime is no more than sfPriceMaxAge seconds before the
 * Ripple-epoch parent close time moved to the Unix epoch. A missing Oracle, a
 * stale one, one whose latest OracleSet omitted the pair, or one quoting 0
 * gives no quote. The sorted quotes yield the lower and upper middle; fewer
 * than a majority of the listed Oracles is tecSTALE_PRICE. Oracle pairs name
 * currencies only, so an MPT on either side of a priced pair is an internal
 * error. An Oracle quotes whole units, while an XRP amount reads as a Number of
 * drops, so the quote is divided by kDropsPerXrp for XRP collateral and
 * multiplied by it for an XRP vault.
 */
std::expected<CollateralPrice, TER>
collateralPrice(ReadView const& view, SLE::ConstRef broker, Asset const& vaultAsset)
{
    auto const collateralAsset = broker->at(~sfCollateralAsset);
    if (!collateralAsset)
        return std::unexpected(tecINTERNAL);

    if (*collateralAsset == vaultAsset)
        return CollateralPrice{.low = Number{1}, .high = Number{1}};

    if (!collateralAsset->holds<Issue>() || !vaultAsset.holds<Issue>())
        return std::unexpected(tecINTERNAL);

    Currency const& baseAsset = collateralAsset->get<Issue>().currency;
    Currency const& quoteAsset = vaultAsset.get<Issue>().currency;
    std::int64_t const priceMaxAge = broker->at(~sfPriceMaxAge).value_or(0);
    Number const unitScale = oracleUnitScale(*collateralAsset, vaultAsset);
    std::int64_t const now =
        view.parentCloseTime().time_since_epoch().count() + kEpochOffset.count();

    auto const& oracles = broker->getFieldArray(sfPriceOracles);
    std::vector<Number> quotes;
    quotes.reserve(oracles.size());
    for (auto const& listed : oracles)
    {
        auto const oracle = view.read(keylet::oracle(listed[sfOwner], listed[sfOracleDocumentID]));
        if (!oracle || now - std::int64_t{oracle->at(sfLastUpdateTime)} > priceMaxAge)
            continue;

        auto const& series = oracle->getFieldArray(sfPriceDataSeries);
        auto const entry = std::ranges::find_if(series, [&](STObject const& data) {
            return data.getFieldCurrency(sfBaseAsset).currency() == baseAsset &&
                data.getFieldCurrency(sfQuoteAsset).currency() == quoteAsset &&
                data.isFieldPresent(sfAssetPrice) && data.getFieldU64(sfAssetPrice) != 0;
        });
        if (entry == series.end())
            continue;

        int const scale = entry->isFieldPresent(sfScale) ? entry->getFieldU8(sfScale) : 0;
        quotes.emplace_back(
            Number{STAmount{noIssue(), entry->getFieldU64(sfAssetPrice), -scale}} * unitScale);
    }

    if (quotes.size() < (oracles.size() / 2) + 1)
        return std::unexpected(tecSTALE_PRICE);

    std::ranges::sort(quotes);
    return CollateralPrice{
        .low = quotes[(quotes.size() - 1) / 2],
        .high = quotes[quotes.size() / 2],
    };
}

/* Runs the full-payment computation with the close interest rate and close
 * payment fee both 0 and the final-period refusal skipped, which leaves it no
 * failure path: totalDue is the outstanding principal plus the interest accrued
 * since the last payment, split into vault interest and management fee.
 */
Number
loanCollateralDebt(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset)
{
    auto const [managementFeeRate, periodicRate] = detail::loanRatesFor(loan, broker);
    return detail::computeFullPayment(
               vaultAsset,
               view,
               loan,
               periodicRate,
               managementFeeRate,
               TenthBips32{0},
               kNumZero,
               true,
               beast::Journal{beast::Journal::getNullSink()})
        .value()
        .totalDue;
}

Number
loanLTV(Number const& debt, STAmount const& collateral, Number const& price)
{
    Number const collateralValue = Number{collateral} * price;
    if (collateralValue <= beast::kZero)
        return Number::max();
    return debt / collateralValue;
}

/* Solves (debt − r) / (collateralValue − r(1 + bonus)) = target for r, with
 * the rates as integer tenth-basis-points over a unity of 100,000 so the
 * denominator 1 − target(1 + bonus) is exact.
 */
Number
repayToHealth(
    Number const& debt,
    Number const& collateralValue,
    TenthBips32 target,
    TenthBips32 bonus)
{
    std::int64_t const unity = kTenthBipsPerUnity.value();
    std::int64_t const denominator =
        (unity * unity) - (std::int64_t{target.value()} * (unity + bonus.value()));
    XRPL_ASSERT(denominator > 0, "xrpl::repayToHealth : target times bonus below unity");
    return (debt - tenthBipsOfValue(collateralValue, target)) * Number{unity * unity} /
        Number{denominator};
}

bool
loanLTVAbove(Number const& debt, STAmount const& collateral, Number const& price, TenthBips32 level)
{
    return loanLTV(debt, collateral, price) > tenthBipsOfValue(Number{1}, level);
}

TER
canPostCollateral(
    ReadView const& view,
    AccountID const& borrower,
    AccountID const& brokerPseudo,
    STAmount const& amount,
    beast::Journal j)
{
    Asset const& asset = amount.asset();
    if (auto const ter = canTransfer(view, asset, borrower, brokerPseudo))
        return ter;
    if (auto const ter = checkDepositFreeze(view, borrower, brokerPseudo, asset))
        return ter;
    if (auto const ter = requireAuth(view, asset, borrower, AuthType::StrongAuth))
        return ter;
    if (accountHolds(
            view,
            borrower,
            asset,
            FreezeHandling::ZeroIfFrozen,
            AuthHandling::ZeroIfUnauthorized,
            j,
            SpendableHandling::FullBalance) < amount)
    {
        JLOG(j.warn()) << "Borrower does not hold the collateral.";
        return tecINSUFFICIENT_FUNDS;
    }
    return tesSUCCESS;
}

TER
canReturnCollateral(
    ReadView const& view,
    AccountID const& brokerPseudo,
    AccountID const& borrower,
    Asset const& collateralAsset)
{
    if (auto const ter = canTransfer(view, collateralAsset, brokerPseudo, borrower))
        return ter;
    if (auto const ter =
            checkWithdrawFreeze(view, brokerPseudo, borrower, borrower, collateralAsset))
        return ter;
    return requireAuth(view, collateralAsset, borrower, AuthType::StrongAuth);
}

/* A repaid Loan has no debt and a Loan without collateral has nothing to cure,
 * so either call clears without a price; otherwise the call clears only when a
 * fresh price puts LTV(priceHigh) at or below sfLTVMaintenance.
 */
void
clearMarginCallIfCured(
    ReadView const& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset)
{
    if (!loan->isFieldPresent(sfMarginCallTime))
        return;
    STAmount const collateral = loan->at(~sfCollateralAmount).valueOr(STAmount{});
    if (loan->at(sfPaymentRemaining) == 0 || collateral <= beast::kZero)
    {
        loan->makeFieldAbsent(sfMarginCallTime);
        return;
    }
    auto const price = collateralPrice(view, broker, vaultAsset);
    if (!price)
        return;
    if (!loanLTVAbove(
            loanCollateralDebt(view, loan, broker, vaultAsset),
            collateral,
            price->high,
            TenthBips32{broker->at(sfLTVMaintenance)}))
        loan->makeFieldAbsent(sfMarginCallTime);
}

/* XRP is the AccountRoot balance and an MPT the MPToken amount; an IOU is the trust line balance,
 * negated when the holder is the line's high account. LoanBrokerSet and VaultCreate create the
 * pseudo-accounts and their holdings of the Vault and collateral assets, and they last until the
 * LoanBroker or Vault is deleted, so a missing one is never read.
 */
STAmount
loanLineBalance(ReadView const& view, AccountID const& holder, Asset const& asset)
{
    if (asset.native())
    {
        auto const account = view.read(keylet::account(holder));
        if (!account)                // LCOV_EXCL_LINE
            return STAmount{asset};  // LCOV_EXCL_LINE
        return account->getFieldAmount(sfBalance);
    }
    if (asset.holds<MPTIssue>())
    {
        auto const token = view.read(keylet::mptoken(asset.get<MPTIssue>().getMptID(), holder));
        if (!token)                  // LCOV_EXCL_LINE
            return STAmount{asset};  // LCOV_EXCL_LINE
        return STAmount{asset, Number{static_cast<std::int64_t>(token->getFieldU64(sfMPTAmount))}};
    }
    auto const& issue = asset.get<Issue>();
    auto const line = view.read(keylet::trustLine(holder, issue));
    if (!line)                   // LCOV_EXCL_LINE
        return STAmount{asset};  // LCOV_EXCL_LINE
    Number const balance = line->getFieldAmount(sfBalance);
    return STAmount{asset, holder > issue.account ? -balance : balance};
}

/* The difference rounded down lands on the target unless it needs a 17th digit; then the balance,
 * stored rounded to nearest, lands on the target or one unit below it, and a second send of that
 * unit lands exactly. No single 16-digit send does when the target is odd and the first lands
 * half a unit below.
 */
std::pair<STAmount, STAmount>
loanLandingSends(Asset const& asset, Number const& balance, Number const& add)
{
    Number target;
    STAmount first;
    {
        NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
        target = STAmount{asset, balance + add};
        first = STAmount{asset, target - balance};
    }
    Number const landed = STAmount{asset, balance + Number{first}};
    return {first, STAmount{asset, target - landed}};
}

Number
loanLineMoveAmount(
    ReadView const& view,
    AccountID const& holder,
    STAmount const& amount,
    bool toHolder)
{
    if (amount.integral())
        return amount;
    STAmount const line = loanLineBalance(view, holder, amount.asset());
    if (!toHolder)
        return roundToScale(amount, line.exponent(), Number::RoundingMode::Downward);
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    return Number{STAmount{amount.asset(), Number{line} + Number{amount}}} - Number{line};
}

/* An outflow is rounded down to the holding's last digit, which leaves a remainder the holding
 * stores exactly. An inflow is the loanLandingSends of the holding and the amount. What the holding
 * moved is read back, rounded so a record built on it never gains more, or loses less, than the
 * holding did.
 */
std::expected<Number, TER>
loanLineSend(
    ApplyView& view,
    AccountID const& holder,
    STAmount const& amount,
    bool toHolder,
    LoanLineSender const& send)
{
    if (amount.integral())
    {
        if (amount > beast::kZero)
        {
            if (auto const ter = send(amount))
                return std::unexpected(ter);
        }
        return Number{amount};
    }
    Asset const& asset = amount.asset();
    STAmount const before = loanLineBalance(view, holder, asset);
    auto const [first, rest] = toHolder
        ? loanLandingSends(asset, before, amount)
        : std::pair{
              roundToScale(amount, before.exponent(), Number::RoundingMode::Downward),
              STAmount{asset}};
    for (STAmount const& part : {first, rest})
    {
        if (part <= beast::kZero)
            continue;
        if (auto const ter = send(part))
            return std::unexpected(ter);
    }
    STAmount const after = loanLineBalance(view, holder, asset);
    NumberRoundModeGuard const mg(
        toHolder ? Number::RoundingMode::Downward : Number::RoundingMode::Upward);
    return toHolder ? Number{after} - Number{before} : Number{before} - Number{after};
}

std::expected<Number, TER>
loanLineSend(
    ApplyView& view,
    AccountID const& holder,
    AccountID const& counterparty,
    STAmount const& amount,
    bool toHolder,
    beast::Journal j)
{
    AccountID const& from = toHolder ? counterparty : holder;
    AccountID const& to = toHolder ? holder : counterparty;
    return loanLineSend(view, holder, amount, toHolder, [&](STAmount const& part) {
        return accountSend(view, from, to, part, j, {}, WaiveTransferFee::Yes);
    });
}

bool
loanCoverSharesCollateralLine(SLE::ConstRef broker, Asset const& vaultAsset)
{
    return !vaultAsset.integral() && broker->at(~sfCollateralAsset) == vaultAsset;
}

/* Rounding the sum down to the asset's 16 digits, which associateAsset would otherwise round to
 * nearest, keeps a cover inflow on a line shared with collateral from exceeding the line's gain.
 * An outflow is already rounded to the line's last digit, so its sum is exact.
 */
void
loanAdjustCover(SLE::Ref broker, Asset const& vaultAsset, Number const& delta)
{
    if (!loanCoverSharesCollateralLine(broker, vaultAsset))
    {
        broker->at(sfCoverAvailable) += delta;
        return;
    }
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    STAmount const sum{vaultAsset, Number{broker->at(sfCoverAvailable)} + delta};
    broker->at(sfCoverAvailable) = Number{sum};
}

/* sfCollateralAmount moves by what loanLineSend reports the holding moved, rounded down: an inflow
 * records at most the gain; an outflow, rounded to the holding's last digit, which is at least
 * sfCollateralAmount's, leaves a remainder sfCollateralAmount stores exactly. Returning all the
 * collateral forgives what the holding's last digit keeps.
 */
TER
loanCollateralTransfer(
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    AccountID const& counterparty,
    STAmount const& amount,
    bool toLoan,
    beast::Journal j)
{
    STAmount const held = loan->at(~sfCollateralAmount).valueOr(STAmount{amount.asset()});
    // Every caller returns at most sfCollateralAmount.
    // LCOV_EXCL_START
    if (!toLoan && amount > held)
        return tecINTERNAL;
    // LCOV_EXCL_STOP

    auto const moved = loanLineSend(view, broker->at(sfAccount), counterparty, amount, toLoan, j);
    // Preclaim's canPostCollateral or canReturnCollateral, or loanReturnCollateral's own check,
    // has shown the send can be made.
    // LCOV_EXCL_START
    if (!moved)
        return moved.error();
    // LCOV_EXCL_STOP
    if (!toLoan && amount == held)
    {
        loan->at(sfCollateralAmount) = STAmount{amount.asset()};
        return tesSUCCESS;
    }
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    loan->at(sfCollateralAmount) =
        STAmount{held.asset(), toLoan ? Number{held} + *moved : Number{held} - *moved};
    return tesSUCCESS;
}

/* The Debt, and when a payment is past due, the late payment's total due and
 * the Debt after it, read from a copy of the Loan the late payment is applied
 * to; a late payment that leaves no payment remaining settles the Loan alone.
 */
LoanSettlement
loanSettlement(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset)
{
    Number const debt = loanCollateralDebt(view, loan, broker, vaultAsset);
    if (!isPaymentLate(view, loan))
        return LoanSettlement{.debt = debt, .amount = debt};

    auto const afterLate = std::make_shared<SLE>(*loan);
    auto const [managementFeeRate, periodicRate] = detail::loanRatesFor(loan, broker);
    detail::ExtendedPaymentComponents const periodic{
        detail::computePaymentComponents(
            view.rules(), vaultAsset, afterLate, periodicRate, managementFeeRate),
        loan->at(sfLoanServiceFee)};
    // computeLatePayment fails only when no payment is late.
    auto const late =
        detail::computeLatePayment(vaultAsset, view, loan, periodic, managementFeeRate).value();
    detail::doPayment(late, afterLate);
    LoanSettlement settlement{
        .debt = debt, .amount = late.totalDue, .lateDue = late.totalDue, .pastDue = true};
    if (afterLate->at(sfPaymentRemaining) != 0)
        settlement.amount += loanCollateralDebt(view, afterLate, broker, vaultAsset);
    return settlement;
}

bool
loanMarginCallExpired(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Number const& debt,
    Number const& priceHigh)
{
    auto const callTime = loan->at(~sfMarginCallTime);
    if (!callTime)
        return false;
    STAmount const collateral = loan->at(~sfCollateralAmount).value_or(STAmount{});
    std::uint64_t const now = view.parentCloseTime().time_since_epoch().count();
    return now >= std::uint64_t{*callTime} + broker->at(~sfMarginCallPeriod).value_or(0) &&
        loanLTVAbove(debt, collateral, priceHigh, TenthBips32{broker->at(sfLTVMaintenance)});
}

namespace {

// credited × (1 + sfLiquidationBonus) / priceHigh rounded down in collateralAsset; absent when that
// value cannot be represented.
std::optional<STAmount>
liquidationSeizureFloor(
    Asset const& collateralAsset,
    SLE::ConstRef broker,
    Number const& priceHigh,
    Number const& credited)
{
    std::uint32_t const unity = kTenthBipsPerUnity.value();
    std::uint32_t const bonus = broker->at(~sfLiquidationBonus).value_or(0);
    Number const value = credited * Number{unity + bonus} / Number{unity} / priceHigh;
    if (!isRepresentable(collateralAsset, value))
        return std::nullopt;
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    return STAmount{collateralAsset, value};
}

// repay rounded up to the grid a recovery credits AssetsAvailable on: the posterior grid on a
// FixedPrecision Vault and the Vault scale otherwise.
Number
vaultCreditCeiling(ReadView const& view, SLE::ConstRef broker, Number const& repay)
{
    auto const vault = view.read(keylet::vault(broker->at(sfVaultID)));
    if (!vault)        // LCOV_EXCL_LINE
        return repay;  // LCOV_EXCL_LINE
    if (getVaultVersion(vault) == VaultVersion::FixedPrecision)
        return creditToPosteriorAvailableScale(vault, repay, Number::RoundingMode::Upward);
    return roundToAsset(
        vault->at(sfAsset), repay, getVaultScale(vault), Number::RoundingMode::Upward);
}

}  // namespace

/* Eligibility of a Loan being repaid is any of: LTV(priceHigh) above
 * sfLTVLiquidation; an expired margin call; the parent close time past
 * sfNextPaymentDueDate + sfGracePeriod. Its repayment is capped at the
 * loanSettlement amount and, unless the grace period has passed, at the
 * repayment that brings LTV(priceHigh) to sfLTVInitial, rounded up to the loan
 * scale. A defaulted Loan is eligible while sfRecoveryVault + sfRecoveryCover
 * is above 0, and its repayment is capped at that sum. The repayment is the
 * liquidator's amount truncated to the loan scale, within the cap. The seizure
 * is repay × (1 + sfLiquidationBonus) / priceHigh rounded down; when that
 * exceeds sfCollateralAmount or cannot be represented, all of it is seized and
 * repay becomes its value / (1 + sfLiquidationBonus) rounded up to the loan
 * scale and, for a recovery, to the grid the Vault is credited on. The
 * transaction seizes the loanLiquidationSeizure of what it credits once the
 * credits are rounded, or of what a recovery's liquidator pays when that is
 * less, which is at most this seizure.
 */
std::expected<LoanLiquidation, TER>
loanLiquidationTerms(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset,
    STAmount const& amount,
    beast::Journal j)
{
    auto const collateralAsset = broker->at(~sfCollateralAsset);
    if (!collateralAsset || *collateralAsset == vaultAsset)
    {
        JLOG(j.warn()) << "LoanBroker does not take Oracle-priced collateral.";
        return std::unexpected(tecNO_PERMISSION);
    }
    STAmount const collateral = loan->at(~sfCollateralAmount).value_or(STAmount{*collateralAsset});
    if (collateral <= beast::kZero)
    {
        JLOG(j.warn()) << "Loan holds no collateral.";
        return std::unexpected(tecNO_PERMISSION);
    }
    auto const price = collateralPrice(view, broker, vaultAsset);
    if (!price)
        return std::unexpected(price.error());

    std::int32_t const loanScale = loan->at(sfLoanScale);
    Number cap;
    Number lateDue = kNumZero;
    bool pastDue = false;
    if (loan->isFlag(lsfLoanDefault))
    {
        cap = loanRecoveryClaims(loan);
        // LoanPay::preclaim refuses a defaulted Loan whose claims are 0 with tecKILLED.
        // LCOV_EXCL_START
        if (cap <= beast::kZero)
        {
            JLOG(j.warn()) << "Defaulted Loan has no claims to recover.";
            return std::unexpected(tecNO_PERMISSION);
        }
        // LCOV_EXCL_STOP
    }
    else
    {
        LoanSettlement const settlement = loanSettlement(view, loan, broker, vaultAsset);
        Number const& debt = settlement.debt;
        std::uint64_t const now = view.parentCloseTime().time_since_epoch().count();
        bool const pastGrace =
            now > std::uint64_t{loan->at(sfNextPaymentDueDate)} + loan->at(sfGracePeriod);
        bool const aboveLiquidation =
            loanLTVAbove(debt, collateral, price->high, TenthBips32{broker->at(sfLTVLiquidation)});
        if (!aboveLiquidation && !pastGrace &&
            !loanMarginCallExpired(view, loan, broker, debt, price->high))
        {
            JLOG(j.warn()) << "Loan is not liquidatable.";
            return std::unexpected(tecNO_PERMISSION);
        }
        cap = settlement.amount;
        lateDue = settlement.lateDue;
        pastDue = settlement.pastDue;
        if (!pastGrace)
        {
            Number const toHealth = repayToHealth(
                debt,
                Number{collateral} * price->high,
                TenthBips32{broker->at(sfLTVInitial)},
                TenthBips32{broker->at(~sfLiquidationBonus).value_or(0)});
            cap = std::min(
                cap, roundToAsset(vaultAsset, toHealth, loanScale, Number::RoundingMode::Upward));
        }
    }

    std::uint32_t const unity = kTenthBipsPerUnity.value();
    std::uint32_t const bonus = broker->at(~sfLiquidationBonus).value_or(0);
    Number repay = std::min(
        roundToAsset(vaultAsset, amount, loanScale, Number::RoundingMode::TowardsZero), cap);

    std::optional<STAmount> const seizedFloor =
        liquidationSeizureFloor(*collateralAsset, broker, price->high, repay);
    STAmount seized = collateral;
    if (seizedFloor && *seizedFloor <= collateral)
    {
        seized = *seizedFloor;
    }
    else
    {
        repay = roundToAsset(
            vaultAsset,
            Number{seized} * price->high * Number{unity} / Number{unity + bonus},
            loanScale,
            Number::RoundingMode::Upward);
        // A recovery credits the Vault on its own grid, so the repayment is rounded up to it too:
        // the credit then reaches the collateral's value and all of it is seized.
        if (loan->isFlag(lsfLoanDefault))
            repay = vaultCreditCeiling(view, broker, repay);
    }

    if (repay <= beast::kZero || repay < lateDue)
    {
        JLOG(j.warn()) << "Liquidation repays " << repay << ", below the late payment " << lateDue
                       << " or nothing.";
        return std::unexpected(tecINSUFFICIENT_PAYMENT);
    }
    // gcc counts a cleanup branch for the STAmount member; it has no source condition.
    // LCOV_EXCL_START
    return LoanLiquidation{
        .repay = repay, .seized = seized, .priceHigh = price->high, .pastDue = pastDue};
    // LCOV_EXCL_STOP
}

STAmount
loanLiquidationSeizure(
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Number const& priceHigh,
    Number const& credited)
{
    STAmount const collateral = loan->at(sfCollateralAmount);
    auto const seized = liquidationSeizureFloor(collateral.asset(), broker, priceHigh, credited);
    return seized ? std::min(*seized, collateral) : collateral;
}

/* A past-due payment is made first through makeLatePayment. The remainder
 * settles the Loan through computeFullPayment at close rate and close fee 0,
 * for any sfPaymentRemaining, when it reaches the Debt; otherwise it reduces
 * principal through computeOverpaymentComponents at overpayment rate and fee 0
 * and doOverpayment, without lsfLoanOverpayment. doOverpayment reports a
 * reduction it leaves unapplied as tesSUCCESS, which fails the liquidation.
 */
std::expected<LoanPaymentParts, TER>
loanMakeLiquidationPayment(
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset,
    Number const& repay,
    bool pastDue,
    beast::Journal j)
{
    // LoanPay::preclaim and LoanManage::preclaim refuse a repaid Loan.
    // LCOV_EXCL_START
    if (loan->at(sfPaymentRemaining) == 0 || loan->at(sfPrincipalOutstanding) == 0)
        return std::unexpected(tecKILLED);
    // LCOV_EXCL_STOP
    view.update(loan);

    LoanPaymentParts parts;
    Number remaining = repay;
    if (pastDue)
    {
        auto const late =
            detail::makeLatePayment(vaultAsset, view, loan, broker, STAmount{vaultAsset, repay}, j);
        // The payment is late in this ledger and repay covers its late due: loanLiquidationTerms
        // refuses less, and a set-off pays the whole settlement.
        // LCOV_EXCL_START
        if (!late)
            return std::unexpected(late.error());
        // LCOV_EXCL_STOP
        parts += *late;
        remaining -= late->principalPaid + late->interestPaid + late->feePaid;
        if (remaining <= beast::kZero || loan->at(sfPaymentRemaining) == 0)
            return parts;
    }

    auto const [managementFeeRate, periodicRate] = detail::loanRatesFor(loan, broker);
    if (remaining >= loanCollateralDebt(view, loan, broker, vaultAsset))
    {
        // With the final-period refusal skipped computeFullPayment has no failure path.
        auto const full = detail::computeFullPayment(
            vaultAsset,
            view,
            loan,
            periodicRate,
            managementFeeRate,
            TenthBips32{0},
            kNumZero,
            true,
            j);
        parts += detail::doPayment(full.value(), loan);
        return parts;
    }

    std::int32_t const loanScale = loan->at(sfLoanScale);
    auto const reduction = detail::doOverpayment(
        view.rules(),
        vaultAsset,
        loanScale,
        detail::computeOverpaymentComponents(
            view.rules(),
            vaultAsset,
            loanScale,
            remaining,
            TenthBips32{0},
            TenthBips32{0},
            managementFeeRate),
        loan,
        periodicRate,
        managementFeeRate,
        j);
    if (!reduction)
    {
        // doOverpayment reports every refusal as tesSUCCESS.
        JLOG(j.warn()) << "Loan refuses the liquidation's principal reduction.";
        return std::unexpected(TER{tecKILLED});
    }
    parts += *reduction;
    return parts;
}

Number
loanRecoveryClaims(SLE::ConstRef loan)
{
    return loan->at(~sfRecoveryVault).value_or(kNumZero) +
        loan->at(~sfRecoveryCover).value_or(kNumZero);
}

TER
loanReturnCollateral(ApplyView& view, SLE::Ref loan, SLE::ConstRef broker, beast::Journal j)
{
    std::optional<STAmount> const held = loan->at(~sfCollateralAmount);
    if (!held || *held <= beast::kZero)
        return tesSUCCESS;
    AccountID const borrower = loan->at(sfBorrower);
    if (!isTesSuccess(canReturnCollateral(view, broker->at(sfAccount), borrower, held->asset())))
        return tesSUCCESS;
    return loanCollateralTransfer(view, loan, broker, borrower, *held, false, j);
}

/* The Vault's share is min(repay, sfRecoveryVault), rounded down to the last
 * digit of a pseudo-account payer's holding, credited as LoanPay credits
 * AssetsAvailable: rounded down at the posterior grid on a FixedPrecision Vault
 * and at the Vault scale otherwise. A repayment reaching sfRecoveryVault clears
 * it, forgiving what the rounding drops, and only then does the rest, up to
 * sfRecoveryCover, go to sfCoverAvailable, rounded down at the posterior cover
 * grid on a FixedPrecision Vault. Otherwise the claim left is rounded up to the
 * 16 digits it is stored at, so it falls exactly, and the cover is credited
 * that fall rounded down to its own 16 digits, at most one unit of its last
 * digit less: across a power of ten no single credit lands both exactly.
 */
LoanRecoveryCredits
loanRecoveryCredits(
    SLE::ConstRef loan,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    Number const& repay,
    std::optional<int> const& payerExponent)
{
    Asset const asset = vault->at(sfAsset);
    bool const fixedPrecision = getVaultVersion(vault) == VaultVersion::FixedPrecision;
    Number const vaultClaim = loan->at(~sfRecoveryVault).value_or(kNumZero);
    Number const coverClaim = loan->at(~sfRecoveryCover).value_or(kNumZero);

    Number vaultRaw = std::min(repay, vaultClaim);
    if (payerExponent && !asset.integral())
        vaultRaw = roundToAsset(asset, vaultRaw, *payerExponent, Number::RoundingMode::Downward);
    STAmount toVault;
    STAmount toVaultRest{asset};
    Number vaultClaimFall;
    if (fixedPrecision)
    {
        toVault = creditToPosteriorAvailableScale(vault, vaultRaw, Number::RoundingMode::Downward);
        vaultClaimFall = toVault;
    }
    else
    {
        vaultClaimFall =
            roundToAsset(asset, vaultRaw, getVaultScale(vault), Number::RoundingMode::Downward);
        std::tie(toVault, toVaultRest) =
            loanLandingSends(asset, vault->at(sfAssetsAvailable), vaultClaimFall);
    }
    bool const vaultRepaid = repay >= vaultClaim;
    Number const coverRaw = vaultRepaid ? std::min(repay - vaultClaim, coverClaim) : kNumZero;
    Number toCover;
    Number coverClaimFall;
    if (fixedPrecision)
    {
        toCover = creditToPosteriorBrokerCoverScale(
            vault, broker, coverRaw, Number::RoundingMode::Downward);
        coverClaimFall = toCover;
    }
    else
    {
        Number claimAfter;
        {
            NumberRoundModeGuard const up(Number::RoundingMode::Upward);
            claimAfter = Number{STAmount{asset, coverClaim - coverRaw}};
        }
        coverClaimFall = coverClaim - claimAfter;
        Number const cover = broker->at(sfCoverAvailable);
        NumberRoundModeGuard const down(Number::RoundingMode::Downward);
        toCover = Number{STAmount{asset, cover + coverClaimFall}} - cover;
    }
    // gcc counts a cleanup branch for the STAmount member; it has no source condition.
    // LCOV_EXCL_START
    return LoanRecoveryCredits{
        .toVault = toVault,
        .toVaultRest = toVaultRest,
        .vaultClaimFall = vaultClaimFall,
        .toCover = toCover,
        .coverClaimFall = coverClaimFall,
        .vaultRepaid = vaultRepaid,
        .coverRepaid = vaultRepaid && repay >= vaultClaim + coverClaim};
    // LCOV_EXCL_STOP
}

namespace {

// The vault claim's fall and the cover credit of credits as amounts at least as large, so a
// holding they are sent into lands on its sum with each.
std::pair<STAmount, STAmount>
recoverySends(Asset const& asset, LoanRecoveryCredits const& credits)
{
    NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
    return {STAmount{asset, credits.vaultClaimFall}, STAmount{asset, credits.toCover}};
}

}  // namespace

Number
loanRecoveryPaid(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    LoanRecoveryCredits const& credits)
{
    auto const [fall, coverCredit] = recoverySends(vault->at(sfAsset), credits);
    return loanLineMoveAmount(view, vault->at(sfAccount), fall, true) +
        loanLineMoveAmount(view, broker->at(sfAccount), coverCredit, true);
}

/* What is left after a set-off is computed from sfCollateralAmount less what the set-off paid, not
 * from a record of it, so it is rounded once: down to 16 digits when it stays on the Loan, into
 * sfCoverAvailable's 16 digits when it goes there, or down to the holding's last digit when it
 * returns.
 */
TER
loanSettleSetOffRemainder(
    ApplyView& view,
    SLE::Ref loan,
    SLE::Ref broker,
    Number const& remaining,
    bool toCover,
    beast::Journal j)
{
    STAmount const held = loan->at(sfCollateralAmount);
    Asset const& asset = held.asset();
    if (toCover)
    {
        loanAdjustCover(broker, asset, remaining);
        loan->at(sfCollateralAmount) = STAmount{asset};
        return tesSUCCESS;
    }
    {
        NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
        loan->at(sfCollateralAmount) = STAmount{asset, std::max(remaining, kNumZero)};
    }
    return loanReturnCollateral(view, loan, broker, j);
}

/* The Vault receives the fall in sfRecoveryVault through loanLineSend and records the credits that
 * land AssetsAvailable on its sum with that fall rounded down. A liquidator pays the cover its
 * credit the same way. A pseudo-account payer pays the Vault from the collateral and moves its
 * cover share to the cover without a send; the collateral left moves on to the cover, without
 * lowering sfRecoveryCover, while that claim is positive, and otherwise to the Borrower.
 */
TER
loanMakeRecoveryPayment(
    ApplyView& view,
    SLE::Ref loan,
    SLE::Ref vault,
    SLE::Ref broker,
    AccountID const& payer,
    LoanRecoveryCredits const& credits,
    beast::Journal j)
{
    Asset const asset = vault->at(sfAsset);
    SLE const& claims = *loan;
    Number const vaultClaim = claims[~sfRecoveryVault].value_or(kNumZero);
    Number const coverClaim = claims[~sfRecoveryCover].value_or(kNumZero);
    auto const& [toVault, toVaultRest, vaultClaimFall, toCover, coverClaimFall, vaultRepaid, coverRepaid] =
        credits;

    // A credit to AssetsAvailable leaves no balance negative and cannot raise LossUnrealized.
    // LCOV_EXCL_START
    if (auto const ter = adjustVaultCash(vault, toVault, j))
        return ter;
    // LCOV_EXCL_STOP
    if (toVaultRest != beast::kZero)
    {
        // The totals are stored at 16 digits after the first credit, as a credit of its own would
        // leave them, before the unit left lands on the sum.
        vault->at(sfAssetsAvailable) = Number{STAmount{asset, vault->at(sfAssetsAvailable)}};
        vault->at(sfAssetsTotal) = Number{STAmount{asset, vault->at(sfAssetsTotal)}};
        // LCOV_EXCL_START
        if (auto const ter = adjustVaultCash(vault, toVaultRest, j))
            return ter;
        // LCOV_EXCL_STOP
    }
    loan->at(sfRecoveryVault) = vaultRepaid ? kNumZero : vaultClaim - vaultClaimFall;
    loan->at(sfRecoveryCover) = coverRepaid ? kNumZero : coverClaim - coverClaimFall;

    AccountID const brokerPseudo = broker->at(sfAccount);
    AccountID const vaultPseudo = vault->at(sfAccount);
    auto const [fall, coverCredit] = recoverySends(asset, credits);
    TER result = tesSUCCESS;
    if (payer == brokerPseudo)
    {
        // The pseudo-account pays from the collateral it holds, the fall on its last digit.
        auto const paid = loanLineSend(view, brokerPseudo, vaultPseudo, fall, false, j);
        // LCOV_EXCL_START
        if (!paid)
            return paid.error();
        // LCOV_EXCL_STOP
        loanAdjustCover(broker, asset, toCover);
        Number remaining;
        {
            NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
            remaining = Number{STAmount{loan->at(sfCollateralAmount)}} - *paid - toCover;
        }
        // Short of both claims the set-off pays all the collateral; what the Vault's grid leaves
        // goes to the cover while it has a claim.
        result = loanSettleSetOffRemainder(
            view,
            loan,
            broker,
            remaining,
            !coverRepaid && Number{loan->at(sfRecoveryCover)} > beast::kZero,
            j);
    }
    else
    {
        // LoanPay::preclaim checked the liquidator holds sfAmount, at least repay.
        // LCOV_EXCL_START
        if (auto const paid = loanLineSend(view, vaultPseudo, payer, fall, true, j); !paid)
            return paid.error();
        auto const coverPaid = loanLineSend(view, brokerPseudo, payer, coverCredit, true, j);
        if (!coverPaid)
            return coverPaid.error();
        // LCOV_EXCL_STOP
        loanAdjustCover(broker, asset, *coverPaid);
        if (coverRepaid)
            result = loanReturnCollateral(view, loan, broker, j);
    }
    // loanReturnCollateral sends only after canReturnCollateral has passed.
    // LCOV_EXCL_START
    if (!isTesSuccess(result))
        return result;
    // LCOV_EXCL_STOP

    associateAsset(*loan, asset);
    associateAsset(*broker, asset);
    associateAsset(*vault, asset);
    view.update(vault);
    view.update(broker);
    view.update(loan);
    return tesSUCCESS;
}

}  // namespace xrpl
