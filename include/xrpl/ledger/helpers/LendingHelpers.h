#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/LedgerFormats.h>  // IWYU pragma: keep
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/Units.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

namespace xrpl {

/**
 * Broker cover preclaim precision guard (fixCleanup3_2_0).
 *
 * Prevents a silent sub-ULP no-op where a deposit, withdrawal, or clawback
 * amount is so small that it rounds to zero at sfCoverAvailable's scale.
 * Without this guard, both the pseudo trust-line and sfCoverAvailable would
 * identically absorb the rounded zero, resulting in a successful transaction
 * (tesSUCCESS) where no funds actually moved.
 *
 * @param view       Read view (rules used for amendment gating).
 * @param sleBroker  The loan broker SLE (read-only).
 * @param vaultAsset The underlying vault asset (the broker's cover asset).
 * @param amount     The effective subtraction/addition amount.
 * @param j          Journal for logging.
 * @param logPrefix  Transactor name for log diagnostics.
 *
 * @return tecPRECISION_LOSS if the request rounds to zero at cover scale.
 * tesSUCCESS if the amendment is disabled or the request is safely supra-ULP.
 */
[[nodiscard]] TER
canApplyToBrokerCover(
    ReadView const& view,
    SLE::ConstRef sleBroker,
    Asset const& vaultAsset,
    STAmount const& amount,
    beast::Journal j,
    std::string_view logPrefix);

namespace detail {

/**
 * Return a LoanBroker's posterior live cover exponent after applying an
 * unrounded delta.
 */
[[nodiscard]] int
getPosteriorBrokerCoverScale(SLE::ConstRef vault, SLE::ConstRef broker, Number const& delta);

/**
 * Round a cover outflow delta (cover withdraw, cover clawback, the
 * broker-side decrease of a default's cover credit) at the LoanBroker's
 * posterior live exponent. Safe to round the delta directly for an outflow:
 * amount on the posterior grid of CoverAvailable always leaves CoverAvailable
 * minus amount representable, since the posterior grid is exactly the grid
 * CoverAvailable itself will canonicalize to after the subtraction.
 */
[[nodiscard]] STAmount
roundToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& delta,
    Number::RoundingMode roundingMode);

}  // namespace detail

/**
 * Round a cover debit (cover withdraw, cover clawback, the broker-side
 * decrease of a default's cover credit): amount is the non-negative
 * magnitude leaving CoverAvailable. Negates so the posterior is computed for
 * CoverAvailable minus amount, then negates the result back to a
 * non-negative magnitude, per roundToPosteriorBrokerCoverScale's outflow
 * rationale above. Magnitude in, magnitude out -- unlike the vault-side
 * outflow dispatcher (clampVaultOutflow), which takes and returns a negative
 * delta; callers on each side already hold the value in that side's native
 * form.
 */
[[nodiscard]] STAmount
debitToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& amount,
    Number::RoundingMode roundingMode);

/**
 * Round a cover inflow (cover deposit, LoanPay's fee redirect into cover)
 * into CoverAvailable by flooring the sum rather than the delta:
 * credit = floor16(CoverAvailable + raw) - CoverAvailable, never finer
 * than the Vault's base exponent (-Scale). See
 * creditToPosteriorAvailableScale's doc for why the sum, not the delta,
 * must be floored; the same reasoning applies to CoverAvailable.
 */
[[nodiscard]] STAmount
creditToPosteriorBrokerCoverScale(
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    Number const& raw,
    Number::RoundingMode roundingMode);

/**
 * Check whether amount is an admissible optional cover inflow.
 *
 * Legacy and CashBasis Vaults always succeed. A LoanBroker attached to a
 * FixedPrecision Vault must remain at the Vault's base scale after applying
 * the rounded amount, and its posterior CoverAvailable must stay within the
 * Open zone.
 *
 * LoanPay's fee redirect into cover is a mandatory inflow and does not call
 * this check, so it can push CoverAvailable past the Open zone limit this
 * check enforces. Once that happens, every subsequent LoanBrokerCoverDeposit
 * returns tecLIMIT_EXCEEDED until the owner withdraws cover back under the
 * limit; LoanBrokerCoverWithdraw and LoanBrokerCoverClawback are unaffected.
 */
[[nodiscard]] TER
checkOptionalBrokerCoverInflow(SLE::ConstRef vault, SLE::ConstRef broker, STAmount const& amount);

// Lending protocol has dependencies, so capture them here.
bool
checkLendingProtocolDependencies(Rules const& rules, STTx const& tx);

/**
 * The accounts and asset that LoanManage::defaultLoan's fixCleanup3_4_0
 * freeze/lock exemption applies to.
 *
 * defaultLoan moves funds from the LoanBroker pseudo-account to the Vault
 * pseudo-account via accountSend. Since neither is the vault asset's
 * issuer, this is a third-party transfer that transits through the issuer in
 * two hops (broker -> issuer, issuer -> vault; see
 * directSendNoLimitIOU/directSendNoLimitMPT), so the exemption must cover
 * both the issuer/broker and issuer/vault pairs, not a direct broker/vault
 * pair. asset scopes it further to the vault's own currency/MPT issuance,
 * so an unrelated one the same accounts happen to hold is still protected.
 */
struct LoanDefaultFreezeExemptAccounts
{
    AccountID issuer;
    AccountID broker;
    AccountID vault;
    Asset asset;
};

/**
 * Resolves the accounts and asset a LoanManage default transaction is
 * exempt from freeze/lock for.
 *
 * @param view Ledger view used to resolve the Loan -> LoanBroker -> Vault
 * chain.
 * @param tx The transaction under invariant review.
 * @return The exempt accounts and asset if tx is a ttLOAN_MANAGE
 * transaction with the tfLoanDefault flag set, fixCleanup3_4_0 is
 * enabled, and the loan/broker/vault objects it references can all be
 * resolved; std::nullopt otherwise.
 */
[[nodiscard]] std::optional<LoanDefaultFreezeExemptAccounts>
getLoanDefaultFreezeExemptAccounts(ReadView const& view, STTx const& tx);

static constexpr std::uint32_t kSecondsInYear = 365 * 24 * 60 * 60;

Number
loanPeriodicRate(TenthBips32 interestRate, std::uint32_t paymentInterval);

/**
 * Assets a vault earns per second from a loan at its current principal
 * outstanding: the loan's interest less the broker's management fee, which
 * is the share of each payment's interest the vault receives.
 *
 * Equation (27) of XLS-66 is linear in elapsed time, and sfPaymentInterval
 * cancels out of it, so a loan's accrual rate depends only on its principal,
 * its interest rate and its broker's sfManagementFeeRate, which is fixed when
 * the broker is created. Principal is flat between payments, which makes the
 * rate piecewise-constant with breakpoints exactly at the events that update
 * it, so summing it across a vault's loans is exact, not an approximation.
 *
 * @param loanSle The Loan SLE.
 * @param brokerSle The LoanBroker SLE the loan belongs to.
 */
inline Number
loanAccrualRate(SLE::ConstRef loanSle, SLE::ConstRef brokerSle)
{
    Number const principalOutstanding = loanSle->at(sfPrincipalOutstanding);
    TenthBips32 const interestRate{loanSle->at(sfInterestRate)};
    if (interestRate == TenthBips32{0} || principalOutstanding <= Number{})
        return Number{};

    Number const interest = tenthBipsOfValue(principalOutstanding, interestRate);
    TenthBips16 const managementFeeRate{brokerSle->at(sfManagementFeeRate)};
    return (interest - tenthBipsOfValue(interest, managementFeeRate)) / Number{kSecondsInYear};
}

/**
 * Scheduled interest a loan still owes its vault, net of the broker's
 * management fee.
 *
 * @param loanSle The Loan SLE.
 */
inline Number
loanInterestOutstanding(SLE::ConstRef loanSle)
{
    return Number{loanSle->at(sfTotalValueOutstanding)} - loanSle->at(sfPrincipalOutstanding) -
        loanSle->at(sfManagementFeeOutstanding);
}

/**
 * Settle a loan on an accrual vault at the ledger's close time: the interest
 * it earned at its accrual rate since its sfLastAccrualTime, capped at the
 * interest it still owes and rounded down at the loan's scale, moves from the
 * vault's sfUnearnedInterest into the loan's sfAccruedInterest and the vault's
 * sfAssetsTotal (rounded down onto sfAssetsTotal's grid). The loan's clock
 * moves to the close time and sfAccrualAnchor with it. An impaired loan earns
 * nothing and is not in the anchor, so only its clock moves.
 *
 * @param view The ledger view, for the close time.
 * @param loanSle The Loan SLE.
 * @param brokerSle The LoanBroker SLE the loan belongs to.
 * @param vaultSle The Vault SLE the loan lends from.
 */
void
accrueLoan(ReadView const& view, SLE::Ref loanSle, SLE::ConstRef brokerSle, SLE::Ref vaultSle);

/**
 * Change a vault's sfAccrualRate by delta for a loan whose clock reads the
 * ledger's close time, moving sfAccrualAnchor by delta times that time so the
 * vault's accrued interest does not jump. A vault left with no rate has its
 * anchor reset.
 *
 * @param view The ledger view, for the close time.
 * @param vaultSle The Vault SLE.
 * @param delta The change in the vault's accrual rate.
 */
void
adjustAccrualRate(ReadView const& view, SLE::Ref vaultSle, Number const& delta);

/**
 * Ensure the periodic payment is always rounded consistently
 */
inline Number
roundPeriodicPayment(Asset const& asset, Number const& periodicPayment, std::int32_t scale)
{
    return roundToAsset(asset, periodicPayment, scale, Number::RoundingMode::Upward);
}

/* Represents the breakdown of amounts to be paid and changes applied to the
 * Loan object while processing a loan payment.
 *
 * This structure is returned after processing a loan payment transaction and
 * captures the amounts that need to be paid. The actual ledger entry changes
 * are made in LoanPay based on this structure values.
 *
 * The sum of principalPaid, interestPaid, and feePaid represents the total
 * amount to be deducted from the borrower's account. The valueChange field
 * tracks whether the loan's total value increased or decreased beyond normal
 * amortization.
 *
 * This structure is explained in the XLS-66 spec, section 3.2.4.2 (Payment
 * Processing).
 */
struct LoanPaymentParts
{
    // The amount of principal paid that reduces the loan balance.
    // This amount is subtracted from sfPrincipalOutstanding in the Loan object
    // and paid to the Vault
    Number principalPaid = kNumZero;

    // The total amount of interest paid to the Vault.
    // This includes:
    // - Tracked interest from the amortization schedule
    // - Untracked interest (e.g., late payment penalty interest)
    // This value is always non-negative.
    Number interestPaid = kNumZero;

    // The change in the loan's total value outstanding.
    // - If valueChange < 0: Loan value decreased
    // - If valueChange > 0: Loan value increased
    // - If valueChange = 0: No value adjustment
    //
    // For regular on-time payments, this is always 0. Non-zero values occur
    // when:
    // - Overpayments reduce the loan balance beyond the scheduled amount
    // - Late payments add penalty interest to the loan value
    // - Early full payment may increase or decrease the loan value based on
    // terms
    Number valueChange = kNumZero;

    /* The total amount of fees paid to the Broker.
     * This includes:
     * - Tracked management fees from the amortization schedule
     * - Untracked fees (e.g., late payment fees, service fees, origination
     * fees) This value is always non-negative.
     */
    Number feePaid = kNumZero;

    LoanPaymentParts&
    operator+=(LoanPaymentParts const& other);

    bool
    operator==(LoanPaymentParts const& other) const;
};

/**
 * This structure captures the parts of a loan state.
 *
 *  Whether the values are theoretical (unrounded) or rounded will depend on how
 * it was computed.
 *
 *  Many of the fields can be derived from each other, but they're all provided
 *  here to reduce code duplication and possible mistakes.
 *   e.g.
 *     * interestOutstanding = valueOutstanding - principalOutstanding
 *     * interestDue = interestOutstanding - managementFeeDue
 */
struct LoanState
{
    // Total value still due to be paid by the borrower.
    Number valueOutstanding;
    // Principal still due to be paid by the borrower.
    Number principalOutstanding;
    // Interest still due to be paid to the Vault.
    // This is a portion of interestOutstanding
    Number interestDue;
    // Management fee still due to be paid to the broker.
    // This is a portion of interestOutstanding
    Number managementFeeDue;

    // Interest still due to be paid by the borrower.
    [[nodiscard]] Number
    interestOutstanding() const
    {
        XRPL_ASSERT_PARTS(
            interestDue + managementFeeDue == valueOutstanding - principalOutstanding,
            "xrpl::LoanState::interestOutstanding",
            "other values add up correctly");
        return interestDue + managementFeeDue;
    }
};

/* Describes the initial computed properties of a loan.
 *
 * This structure contains the fundamental calculated values that define a
 * loan's payment structure and amortization schedule. These properties are
 * computed:
 * - At loan creation (LoanSet transaction)
 * - When loan terms change (e.g., after an overpayment that reduces the loan
 * balance)
 */
struct LoanProperties
{
    // The unrounded amount to be paid at each regular payment period.
    // Calculated using the standard amortization formula based on principal,
    // interest rate, and number of payments.
    // The actual amount paid in the LoanPay transaction must be rounded up to
    // the precision of the asset and loan.
    Number periodicPayment;

    // The loan's current state, with all values rounded to the loan's scale.
    LoanState loanState;

    // The scale (decimal places) used for rounding all loan amounts.
    // This is the maximum of:
    // - The asset's native scale
    // - A minimum scale required to represent the periodic payment accurately
    // All loan state values (principal, interest, fees) are rounded to this
    // scale.
    std::int32_t loanScale{};

    // The principal portion of the first payment.
    Number firstPaymentPrincipal;
};

// Some values get re-rounded to the vault scale any time they are adjusted. In
// addition, they are prevented from ever going below zero. This helps avoid
// accumulated rounding errors and leftover dust amounts.
template <class NumberProxy>
void
adjustImpreciseNumber(
    NumberProxy value,
    Number const& adjustment,
    Asset const& asset,
    int vaultScale)
{
    value = roundToAsset(asset, value + adjustment, vaultScale);

    if (*value < beast::kZero)
        value = 0;
}

/**
 * Apply a signed delta to a LoanBroker's DebtTotal: on FixedPrecision Vaults,
 * add the exact delta (DebtTotal moves by exactly the same amount as the
 * Vault's AssetsDeployed, never re-rounded); on Legacy/CashBasis Vaults,
 * round through adjustImpreciseNumber at vaultScale. Shared by LoanSet
 * (origination) and LoanPay (payment, where delta is negative).
 *
 * @param brokerSle The LoanBroker whose DebtTotal is adjusted.
 * @param vaultSle The LoanBroker's Vault.
 * @param delta The signed change to DebtTotal.
 * @param vaultScale The Vault scale the caller captured before changing
 *        AssetsTotal. Legacy/CashBasis round DebtTotal at that scale, not at
 *        the scale after this transaction's AssetsTotal change. Unused on
 *        FixedPrecision Vaults.
 */
void
adjustBrokerDebtTotal(
    SLE::Ref brokerSle,
    SLE::ConstRef vaultSle,
    Number const& delta,
    int vaultScale);

/**
 * Minimum required broker cover, rounded up.
 *
 * DebtTotal is a broker-level aggregate, never rounded at an individual
 * loan's scale. Legacy and CashBasis Vaults round at the live AssetsTotal
 * exponent. FixedPrecision Vaults round at the Vault's base exponent
 * (-Scale, or 0 for integral assets).
 */
Number
minimumBrokerCover(Number const& debtTotal, TenthBips32 coverRateMinimum, SLE::ConstRef vaultSle);

TER
checkLoanGuards(
    Asset const& vaultAsset,
    Number const& principalRequested,
    bool expectInterest,
    std::uint32_t paymentTotal,
    LoanProperties const& properties,
    beast::Journal j);

LoanState
computeTheoreticalLoanState(
    Rules const& rules,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t const paymentRemaining,
    TenthBips32 const managementFeeRate);

// Constructs a valid LoanState object from arbitrary inputs
LoanState
constructLoanState(
    Number const& totalValueOutstanding,
    Number const& principalOutstanding,
    Number const& managementFeeOutstanding);

// Overload of constructLoanState() that reads the three tracked fields
// directly from a Loan ledger object, which always holds rounded values,
// rather than taking them as separate Number arguments.
LoanState
constructLoanState(SLE::ConstRef loan);

Number
computeManagementFee(
    Asset const& asset,
    Number const& interest,
    TenthBips32 managementFeeRate,
    std::int32_t scale);

Number
computeFullPaymentInterest(
    Number const& theoreticalPrincipalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t paymentInterval,
    std::uint32_t prevPaymentDate,
    std::uint32_t startDate,
    TenthBips32 closeInterestRate);

// Returns true if the loan's next payment is late per protocol rules. The
// boundary is amendment-gated: with fixCleanup3_4_0 the due date must be
// strictly in the past, otherwise the exact due-date instant counts as late.
[[nodiscard]] bool
isPaymentLate(ReadView const& view, SLE::ConstRef loanSle);

// Deltas applied to Vault.AssetsTotal and LoanBroker.DebtTotal at a single
// accounting touch point (origination, payment, impair/unimpair/default).
struct AccountingDeltas
{
    Number assetsTotalDelta;
    Number debtTotalDelta;
};

// Instant interest recognition (pre-LendingProtocolV1_1): interest is
// recognized into AssetsTotal/DebtTotal immediately, at origination.
namespace instant_recognition {

// LoanSet origination: what's added to Vault.AssetsTotal and LoanBroker.DebtTotal
AccountingDeltas
loanOriginationDeltas(Number const& principalRequested, Number const& interestDue);

// LoanSet origination: would recognizing this loan's interest push
// Vault.AssetsTotal past Vault.AssetsMaximum?
bool
loanOriginationExceedsVaultMaximum(
    Number const& vaultMaximum,
    Number const& vaultTotal,
    Number const& interestDue);

// LoanManage impair/unimpair/default: the vault's exposure to this loan
Number
loanVaultExposure(SLE::ConstRef loanSle);

// LoanPay: what's added to Vault.AssetsTotal and subtracted from LoanBroker.DebtTotal for a payment
AccountingDeltas
loanPaymentDeltas(LoanPaymentParts const& parts);

}  // namespace instant_recognition

// Cash-basis (LendingProtocolV1_1) recognition model: AssetsTotal/DebtTotal
// are principal-only, interest is recognized only as it's actually paid.
namespace cash_basis {

AccountingDeltas
loanOriginationDeltas(Number const& principalRequested);

Number
loanVaultExposure(SLE::ConstRef loanSle);

AccountingDeltas
loanPaymentDeltas(LoanPaymentParts const& parts);

}  // namespace cash_basis

// Public dispatchers: pick cash_basis:: if the Vault's LEVersion
// (VaultHelpers::getVaultVersion) is CashBasis or later (CashBasis or
// FixedPrecision), else instant_recognition::. These are the only entry
// points transactors call.
AccountingDeltas
loanOriginationDeltas(
    SLE::ConstRef vaultSle,
    Number const& principalRequested,
    Number const& interestDue);

bool
loanOriginationExceedsVaultMaximum(
    SLE::ConstRef vaultSle,
    Number const& vaultTotal,
    Number const& interestDue);

Number
loanVaultExposure(SLE::ConstRef vaultSle, SLE::ConstRef loanSle);

AccountingDeltas
loanPaymentDeltas(SLE::ConstRef vaultSle, LoanPaymentParts const& parts);

namespace detail {
// These classes and functions should only be accessed by LendingHelper
// functions and unit tests

enum class PaymentSpecialCase { None, Final, Extra };

/* Represents a single loan payment component parts.

* This structure captures the "delta" (change) values that will be applied to
* the tracked fields in the Loan ledger object when a payment is processed.
*
* These are called "deltas" because they represent the amount by which each
* corresponding field in the Loan object will be reduced.
* They are "tracked" as they change tracked loan values.
*/
struct PaymentComponents
{
    // The change in total value outstanding for this payment.
    // This amount will be subtracted from sfTotalValueOutstanding in the Loan
    // object. Equal to the sum of trackedPrincipalDelta,
    // trackedInterestPart(), and trackedManagementFeeDelta.
    Number trackedValueDelta;

    // The change in principal outstanding for this payment.
    // This amount will be subtracted from sfPrincipalOutstanding in the Loan
    // object, representing the portion of the payment that reduces the
    // original loan amount.
    Number trackedPrincipalDelta;

    // The change in management fee outstanding for this payment.
    // This amount will be subtracted from sfManagementFeeOutstanding in the
    // Loan object. This represents only the tracked management fees from the
    // amortization schedule and does not include additional untracked fees
    // (such as late payment fees) that go directly to the broker.
    Number trackedManagementFeeDelta;

    // Indicates if this payment has special handling requirements.
    // - none: Regular scheduled payment
    // - final: The last payment that closes out the loan
    // - extra: An additional payment beyond the regular schedule (overpayment)
    PaymentSpecialCase specialCase = PaymentSpecialCase::None;

    /**
     * Calculates the tracked interest portion of this payment.
     * This is derived from the other components as:
     * trackedValueDelta - trackedPrincipalDelta - trackedManagementFeeDelta
     *
     * @return The amount of tracked interest included in this payment that
     *         will be paid to the vault.
     */
    [[nodiscard]] Number
    trackedInterestPart() const;
};

/* Extends PaymentComponents with untracked payment amounts.
 *
 * This structure adds untracked fees and interest to the base
 * PaymentComponents, representing amounts that don't affect the Loan object's
 * tracked state but are still part of the total payment due from the borrower.
 *
 * Untracked amounts include:
 * - Late payment fees that go directly to the Broker
 * - Late payment penalty interest that goes directly to the Vault
 * - Service fees
 *
 * The key distinction is that tracked amounts reduce the Loan object's state
 * (sfTotalValueOutstanding, sfPrincipalOutstanding,
 * sfManagementFeeOutstanding), while untracked amounts are paid directly to the
 * recipient without affecting the loan's amortization schedule.
 */
struct ExtendedPaymentComponents : public PaymentComponents
{
    // Additional management fees that go directly to the Broker.
    // This includes fees not part of the standard amortization schedule
    // (e.g., late fees, service fees, origination fees).
    // This value may be negative, though the final value returned in
    // LoanPaymentParts.feePaid will never be negative.
    Number untrackedManagementFee;

    // Additional interest that goes directly to the Vault.
    // This includes interest not part of the standard amortization schedule
    // (e.g., late payment penalty interest).
    // This value may be negative, though the final value returned in
    // LoanPaymentParts.interestPaid will never be negative.
    Number untrackedInterest;

    // The complete amount due from the borrower for this payment.
    // Calculated as: trackedValueDelta + untrackedInterest +
    // untrackedManagementFee
    //
    // This value is used to validate that the payment amount provided by the
    // borrower is sufficient to cover all components of the payment.
    Number totalDue;

    ExtendedPaymentComponents(PaymentComponents const& p, Number fee, Number interest = kNumZero)
        : PaymentComponents(p)
        , untrackedManagementFee(fee)
        , untrackedInterest(interest)
        , totalDue(trackedValueDelta + untrackedInterest + untrackedManagementFee)
    {
    }
};

/* Represents the differences between two loan states.
 *
 * This structure is used to capture the change in each component of a loan's
 * state, typically when computing the difference between two LoanState objects
 * (e.g., before and after a payment). It is a convenient way to capture changes
 * in each component. How that difference is used depends on the context.
 */
struct LoanStateDeltas
{
    // The difference in principal outstanding between two loan states.
    Number principal;

    // The difference in interest due between two loan states.
    Number interest;

    // The difference in management fee outstanding between two loan states.
    Number managementFee;

    /**
     * Calculates the total change across all components.
     * @return The sum of principal, interest, and management fee deltas.
     */
    [[nodiscard]] Number
    total() const
    {
        return principal + interest + managementFee;
    }

    // Ensures all delta values are non-negative.
    void
    nonNegative();
};

std::expected<std::pair<LoanPaymentParts, LoanProperties>, TER>
tryOverpayment(
    Rules const& rules,
    Asset const& asset,
    std::int32_t loanScale,
    ExtendedPaymentComponents const& overpaymentComponents,
    LoanState const& roundedLoanState,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentRemaining,
    TenthBips16 const managementFeeRate,
    beast::Journal j);

[[nodiscard]] Number
computePowerMinusOne(Number const& periodicRate, std::uint32_t paymentsRemaining);

[[nodiscard]] Number
computePowerMinusOneHybrid(Number const& periodicRate, std::uint32_t paymentsRemaining);

[[nodiscard]] Number
computePaymentFactor(
    Rules const& rules,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining);

std::pair<Number, Number>
computeInterestAndFeeParts(
    Asset const& asset,
    Number const& interest,
    TenthBips16 managementFeeRate,
    std::int32_t loanScale);

Number
loanPeriodicPayment(
    Rules const& rules,
    Number const& principalOutstanding,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining);

Number
loanPrincipalFromPeriodicPayment(
    Rules const& rules,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining);

Number
loanLatePaymentInterest(
    Number const& principalOutstanding,
    TenthBips32 lateInterestRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t nextPaymentDueDate);

Number
loanAccruedInterest(
    Number const& principalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t startDate,
    std::uint32_t prevPaymentDate,
    std::uint32_t paymentInterval);

ExtendedPaymentComponents
computeOverpaymentComponents(
    Rules const& rules,
    Asset const& asset,
    int32_t const loanScale,
    Number const& overpayment,
    TenthBips32 const overpaymentInterestRate,
    TenthBips32 const overpaymentFeeRate,
    TenthBips16 const managementFeeRate);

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
    TenthBips16 managementFeeRate);

}  // namespace detail

detail::LoanStateDeltas
operator-(LoanState const& lhs, LoanState const& rhs);

LoanState
operator-(LoanState const& lhs, detail::LoanStateDeltas const& rhs);

LoanState
operator+(LoanState const& lhs, detail::LoanStateDeltas const& rhs);

LoanProperties
computeLoanProperties(
    Rules const& rules,
    Asset const& asset,
    Number const& principalOutstanding,
    TenthBips32 interestRate,
    std::uint32_t paymentInterval,
    std::uint32_t paymentsRemaining,
    TenthBips32 managementFeeRate,
    std::int32_t minimumScale);

LoanProperties
computeLoanProperties(
    Rules const& rules,
    Asset const& asset,
    Number const& principalOutstanding,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining,
    TenthBips32 managementFeeRate,
    std::int32_t minimumScale);

bool
isRounded(Asset const& asset, Number const& value, std::int32_t scale);

// Indicates what type of payment is being made.
// regular, late, and full are mutually exclusive.
// overpayment is an "add on" to a regular payment, and follows that path with
// potential extra work at the end.
enum class LoanPaymentType { Regular = 0, Late, Full, Overpayment };

std::expected<LoanPaymentParts, TER>
loanMakePayment(
    Asset const& asset,
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef brokerSle,
    STAmount const& amount,
    LoanPaymentType const paymentType,
    beast::Journal j);

/**
 * The price of a LoanBroker's sfCollateralAsset in its Vault's asset, per
 * Number unit of each (a drop for XRP): the lower and upper middle of the
 * fresh Oracle quotes, equal when the number of quotes is odd.
 */
struct CollateralPrice
{
    Number low;
    Number high;
};

/**
 * Price a LoanBroker's sfCollateralAsset in vaultAsset from its sfPriceOracles.
 *
 * A quote is an Oracle's PriceData for (collateral currency, vault currency)
 * carrying an AssetPrice above 0, counted only when the Oracle's sfLastUpdateTime is at
 * most sfPriceMaxAge seconds before the parent close time.
 *
 * @param view Ledger the Oracles are read from.
 * @param broker LoanBroker carrying sfCollateralAsset.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 * @return {1, 1} without reading any Oracle when the collateral is vaultAsset;
 *     otherwise the middle of the fresh quotes, or tecSTALE_PRICE when fewer
 *     than floor(n/2)+1 of the n listed Oracles give one.
 */
[[nodiscard]] std::expected<CollateralPrice, TER>
collateralPrice(ReadView const& view, SLE::ConstRef broker, Asset const& vaultAsset);

/**
 * The amount that settles a Loan in full now: the full payment's total due
 * with the close interest rate and the close payment fee both 0, defined for
 * every sfPaymentRemaining including the last.
 *
 * @param view Ledger whose parent close time accrues the interest.
 * @param loan The Loan.
 * @param broker The Loan's LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 */
[[nodiscard]] Number
loanCollateralDebt(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset);

/**
 * Loan-to-value as a fraction: debt / (collateral × price).
 *
 * @return Number::max(), above every level, when the collateral is worth 0.
 */
[[nodiscard]] Number
loanLTV(Number const& debt, STAmount const& collateral, Number const& price);

/**
 * The repayment that, seizing repayment × (1 + bonus) of collateral value,
 * brings the loan-to-value to target: (debt − target·collateralValue) /
 * (1 − target·(1 + bonus)).
 *
 * @param debt The Loan's debt.
 * @param collateralValue The collateral valued in the Vault's asset.
 * @param target Loan-to-value to land on, in 1/10 bps.
 * @param bonus Liquidation bonus, in 1/10 bps.
 * @return Positive when debt / collateralValue exceeds target.
 * @note Requires target × (1 + bonus) < 1.
 */
[[nodiscard]] Number
repayToHealth(
    Number const& debt,
    Number const& collateralValue,
    TenthBips32 target,
    TenthBips32 bonus);

/**
 * Whether loan-to-value at price is above level.
 *
 * @param debt The Loan's debt.
 * @param collateral The collateral held for the Loan.
 * @param price Price of one unit of collateral in the Vault's asset.
 * @param level Loan-to-value level, in 1/10 bps.
 */
[[nodiscard]] bool
loanLTVAbove(
    Number const& debt,
    STAmount const& collateral,
    Number const& price,
    TenthBips32 level);

/**
 * Check that the Borrower can post amount of collateral to a LoanBroker's
 * pseudo-account: transferable, unfrozen, authorized, and held.
 *
 * @param view Ledger to check.
 * @param borrower Account posting the collateral.
 * @param brokerPseudo The LoanBroker's pseudo-account.
 * @param amount Collateral to post, in the LoanBroker's sfCollateralAsset.
 * @param j Journal.
 * @return tesSUCCESS, or the code of the first check that fails
 *     (tecINSUFFICIENT_FUNDS when the Borrower holds less than amount).
 */
[[nodiscard]] TER
canPostCollateral(
    ReadView const& view,
    AccountID const& borrower,
    AccountID const& brokerPseudo,
    STAmount const& amount,
    beast::Journal j);

/**
 * Check that a LoanBroker's pseudo-account can return collateral to the
 * Borrower: transferable, not frozen for the withdrawal, and the Borrower
 * holds an authorized trust line or MPToken for it.
 *
 * @param view Ledger to check.
 * @param brokerPseudo The LoanBroker's pseudo-account.
 * @param borrower Account receiving the collateral.
 * @param collateralAsset The LoanBroker's sfCollateralAsset.
 */
[[nodiscard]] TER
canReturnCollateral(
    ReadView const& view,
    AccountID const& brokerPseudo,
    AccountID const& borrower,
    Asset const& collateralAsset);

/**
 * Clear a Loan's open margin call once the Loan is cured: repaid, holding no
 * collateral, or LTV(priceHigh) at most sfLTVMaintenance with a fresh price. A
 * stale price leaves the call open.
 *
 * @param view Ledger the Oracles are read from.
 * @param loan The Loan; the caller updates it.
 * @param broker The Loan's LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 */
void
clearMarginCallIfCured(
    ReadView const& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset);

/**
 * What an account holds of asset, in its own terms.
 *
 * @param view Ledger to read.
 * @param holder The account, a LoanBroker or Vault pseudo-account.
 * @param asset The asset held.
 * @return The XRP balance, MPToken amount or trust line balance; zero when the
 *     account has no holding.
 */
[[nodiscard]] STAmount
loanLineBalance(ReadView const& view, AccountID const& holder, Asset const& asset);

/**
 * The sends that take a 16-digit balance of asset to its sum with add rounded
 * down to 16 digits: the difference rounded down to 16 digits, then the unit
 * by which a balance stored rounded to nearest falls short of the sum.
 *
 * @param asset A non-integral asset.
 * @param balance The balance before the sends.
 * @param add What is added, at least zero.
 * @return The first send and the second, zero when the first lands.
 */
[[nodiscard]] std::pair<STAmount, STAmount>
loanLandingSends(Asset const& asset, Number const& balance, Number const& add);

/**
 * What loanLineSend moves on holder's holding of amount's asset: an outflow
 * rounded down to the holding's last digit, so the holding lands exactly; an
 * inflow what takes the holding to its sum with amount rounded down to 16
 * digits. XRP and MPT amounts move whole.
 *
 * @param view Ledger the holding is read from.
 * @param holder A LoanBroker or Vault pseudo-account.
 * @param amount The amount requested, at least zero.
 * @param toHolder True for an inflow, false for an outflow.
 * @return At most amount; zero when the holding cannot move by any part of it.
 */
[[nodiscard]] Number
loanLineMoveAmount(
    ReadView const& view,
    AccountID const& holder,
    STAmount const& amount,
    bool toHolder);

/**
 * Sends one part of a loanLineSend; returns its result.
 */
using LoanLineSender = std::function<TER(STAmount const&)>;

/**
 * Move the loanLineMoveAmount of amount into or out of a pseudo-account's
 * holding, through send: every amount that enters or leaves a LoanBroker
 * pseudo-account's holding of collateral, or of the vault asset where the
 * cover shares that holding, and the vault credit of a set-off or a recovery,
 * goes through here.
 *
 * @param view Ledger to apply to.
 * @param holder The pseudo-account.
 * @param amount The amount requested, at least zero.
 * @param toHolder True for an inflow, false for an outflow.
 * @param send Makes one send between holder and the counterparty.
 * @return What the holding moved, at least zero; the first send failure.
 */
[[nodiscard]] std::expected<Number, TER>
loanLineSend(
    ApplyView& view,
    AccountID const& holder,
    STAmount const& amount,
    bool toHolder,
    LoanLineSender const& send);

/**
 * loanLineSend through accountSend between holder and counterparty, waiving
 * any transfer fee.
 */
[[nodiscard]] std::expected<Number, TER>
loanLineSend(
    ApplyView& view,
    AccountID const& holder,
    AccountID const& counterparty,
    STAmount const& amount,
    bool toHolder,
    beast::Journal j);

/**
 * Whether a LoanBroker's cover shares its pseudo-account's line with
 * collateral: the collateral is the vault asset, and that asset is an IOU.
 *
 * @param broker The LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 */
[[nodiscard]] bool
loanCoverSharesCollateralLine(SLE::ConstRef broker, Asset const& vaultAsset);

/**
 * Add delta to a LoanBroker's sfCoverAvailable, rounding the sum down to the
 * vault asset's precision when loanCoverSharesCollateralLine, so the cover
 * never moves by more than that line.
 *
 * @param broker The LoanBroker; the caller updates it.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 * @param delta The change, negative for an outflow.
 */
void
loanAdjustCover(SLE::Ref broker, Asset const& vaultAsset, Number const& delta);

/**
 * Move collateral between a Loan's LoanBroker pseudo-account and
 * counterparty through loanLineSend, and move the Loan's sfCollateralAmount by
 * what the holding moved, rounded so it records no more than the holding
 * gained and no less than it lost. Returning all of it sets sfCollateralAmount
 * to zero and forgives the remainder below the holding's last digit.
 *
 * @param view Ledger to apply to.
 * @param loan The Loan; the caller updates or inserts it.
 * @param broker The Loan's LoanBroker.
 * @param counterparty The account the collateral comes from or goes to.
 * @param amount Collateral requested, in the LoanBroker's sfCollateralAsset.
 * @param toLoan True to post the collateral, false to return it.
 * @param j Journal.
 * @return The accountSend result; tecINTERNAL when returning more than the
 *     Loan holds.
 */
[[nodiscard]] TER
loanCollateralTransfer(
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    AccountID const& counterparty,
    STAmount const& amount,
    bool toLoan,
    beast::Journal j);

/**
 * What a tfLoanLiquidate LoanPay repays and the most it seizes.
 */
struct LoanLiquidation
{
    // Vault asset the liquidation applies to the Loan, on the loan scale.
    Number repay;

    // Collateral repay seizes before its credits are rounded; the liquidation
    // seizes loanLiquidationSeizure of what it credits, at most this.
    STAmount seized;

    // The upper middle price of the collateral.
    Number priceHigh;

    // A payment is past due, so the repayment makes the late payment first.
    bool pastDue = false;
};

/**
 * What settles a Loan in full now.
 */
struct LoanSettlement
{
    // The Loan's debt, loanCollateralDebt.
    Number debt;

    // The repayment that settles the Loan: debt, or when a payment is past due,
    // its late payment plus the debt after it.
    Number amount;

    // The total due of the past-due late payment; 0 when none is past due.
    Number lateDue{};

    // A payment is past due.
    bool pastDue = false;
};

/**
 * The repayment that settles a Loan now, making any past-due payment first.
 *
 * @param view Ledger whose parent close time accrues the interest.
 * @param loan The Loan, not repaid.
 * @param broker The Loan's LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 * @return The settlement.
 */
[[nodiscard]] LoanSettlement
loanSettlement(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset);

/**
 * Whether a Loan's margin call has expired: the parent close time is at least
 * sfMarginCallTime + sfMarginCallPeriod and LTV(priceHigh) is still above
 * sfLTVMaintenance.
 *
 * @param view Ledger whose parent close time is checked.
 * @param loan The Loan.
 * @param broker The Loan's LoanBroker.
 * @param debt The Loan's debt.
 * @param priceHigh The upper middle price of the collateral.
 */
[[nodiscard]] bool
loanMarginCallExpired(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Number const& debt,
    Number const& priceHigh);

/**
 * The repayment and largest seizure of a liquidation offering amount, when the Loan
 * may be liquidated: its LoanBroker prices collateral by Oracle, the price is
 * fresh, the Loan holds collateral, and LTV(priceHigh) is above
 * sfLTVLiquidation, its margin call has expired, a payment is past due and
 * its grace period, or the Loan is defaulted with sfRecoveryVault +
 * sfRecoveryCover above 0 (a recovery, repaying at most those claims).
 *
 * @param view Ledger to read.
 * @param loan The Loan, not repaid.
 * @param broker The Loan's LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 * @param amount The liquidator's sfAmount, in vaultAsset.
 * @param j Journal.
 * @return The terms; tecNO_PERMISSION when the Loan may not be liquidated,
 *     tecSTALE_PRICE when the price is stale, tecINSUFFICIENT_PAYMENT when the
 *     repayment is zero or below a past-due late payment.
 */
[[nodiscard]] std::expected<LoanLiquidation, TER>
loanLiquidationTerms(
    ReadView const& view,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset,
    STAmount const& amount,
    beast::Journal j);

/**
 * The collateral a liquidation seizes for credited, the Vault asset it
 * credits after rounding: credited × (1 + sfLiquidationBonus) / priceHigh
 * rounded down, at most sfCollateralAmount, and all of it when that value
 * cannot be represented in the collateral asset.
 *
 * @param loan The Loan.
 * @param broker The Loan's LoanBroker, taking Oracle-priced collateral.
 * @param priceHigh The upper middle price of the collateral.
 * @param credited The Vault asset the liquidation credits.
 */
[[nodiscard]] STAmount
loanLiquidationSeizure(
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Number const& priceHigh,
    Number const& credited);

/**
 * Apply a liquidation's repayment to a Loan: the late payment first when
 * pastDue, then the rest of the debt at close terms 0 when repay covers it,
 * otherwise a reduction of principal.
 *
 * @param view Ledger to apply to.
 * @param loan The Loan; updated.
 * @param broker The Loan's LoanBroker.
 * @param vaultAsset Asset of the LoanBroker's Vault.
 * @param repay The repayment of loanLiquidationTerms.
 * @param pastDue Whether a payment is past due.
 * @param j Journal.
 * @return The parts paid; tecINSUFFICIENT_PAYMENT when repay is below the late
 *     payment, tecKILLED when the Loan refuses the principal reduction.
 */
[[nodiscard]] std::expected<LoanPaymentParts, TER>
loanMakeLiquidationPayment(
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset,
    Number const& repay,
    bool pastDue,
    beast::Journal j);

/**
 * The claims a defaulted Loan's recovery still repays: sfRecoveryVault plus
 * sfRecoveryCover, each 0 when absent.
 */
[[nodiscard]] Number
loanRecoveryClaims(SLE::ConstRef loan);

/**
 * Send all of a Loan's collateral to its Borrower; when canReturnCollateral
 * refuses, the collateral stays on the Loan.
 *
 * @param view Ledger to apply to.
 * @param loan The Loan; the caller updates or erases it.
 * @param broker The Loan's LoanBroker.
 * @param j Journal.
 * @return tesSUCCESS when the Loan holds none or the Borrower cannot receive
 *     it; otherwise the accountSend result.
 */
[[nodiscard]] TER
loanReturnCollateral(ApplyView& view, SLE::Ref loan, SLE::ConstRef broker, beast::Journal j);

/**
 * What a recovery of a defaulted Loan credits, after rounding, and which
 * claims it clears.
 */
struct LoanRecoveryCredits
{
    // Credited to the Vault's available assets.
    STAmount toVault;

    // Credited to the Vault's available assets after toVault is stored: zero,
    // or on a Vault other than FixedPrecision the amount, at most one unit of
    // sfAssetsAvailable's last digit, by which toVault falls short of the sum.
    STAmount toVaultRest;

    // The fall in sfRecoveryVault, which the payer sends the Vault: toVault, or
    // for an IOU on a Vault other than FixedPrecision toVault and toVaultRest
    // plus less than one unit of sfAssetsAvailable's last digit.
    Number vaultClaimFall;

    // Credited to the LoanBroker's sfCoverAvailable.
    Number toCover;

    // The fall in sfRecoveryCover: toCover, or for an IOU on a Vault other than
    // FixedPrecision up to one unit of the cover's last digit more.
    Number coverClaimFall;

    // The repayment reaches sfRecoveryVault, which it clears.
    bool vaultRepaid = false;

    // The repayment reaches both claims, which it clears.
    bool coverRepaid = false;
};

/**
 * The credits of a recovery repaying repay on a defaulted Loan: the Vault's
 * share up to sfRecoveryVault first, then the cover's up to sfRecoveryCover.
 *
 * @param loan The defaulted Loan.
 * @param vault The LoanBroker's Vault.
 * @param broker The Loan's LoanBroker.
 * @param repay The repayment, in the Vault's asset, at most the two claims.
 * @param payerExponent The exponent of the last digit of a pseudo-account
 *     payer's holding, which the Vault's share is rounded down to.
 * @return The credits loanMakeRecoveryPayment applies.
 */
[[nodiscard]] LoanRecoveryCredits
loanRecoveryCredits(
    SLE::ConstRef loan,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    Number const& repay,
    std::optional<int> const& payerExponent = std::nullopt);

/**
 * What a liquidator pays in a recovery with credits: the loanLineMoveAmount of
 * the vault claim's fall into the Vault pseudo-account's holding and of the
 * cover credit into the LoanBroker pseudo-account's.
 *
 * @param view Ledger the holdings are read from.
 * @param vault The LoanBroker's Vault.
 * @param broker The Loan's LoanBroker.
 * @param credits The loanRecoveryCredits of the repayment.
 */
[[nodiscard]] Number
loanRecoveryPaid(
    ReadView const& view,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    LoanRecoveryCredits const& credits);

/**
 * Settle the collateral a same-asset set-off leaves on a Loan: remaining goes
 * to sfCoverAvailable when toCover, and otherwise to the Borrower through
 * loanReturnCollateral, staying on the Loan when the Borrower cannot receive it.
 *
 * @param view Ledger to apply to.
 * @param loan The Loan; the caller updates it.
 * @param broker The Loan's LoanBroker; the caller updates it.
 * @param remaining sfCollateralAmount less what the set-off paid from it.
 * @param toCover Whether remaining goes to sfCoverAvailable.
 * @param j Journal.
 * @return tesSUCCESS, or the loanReturnCollateral failure.
 */
[[nodiscard]] TER
loanSettleSetOffRemainder(
    ApplyView& view,
    SLE::Ref loan,
    SLE::Ref broker,
    Number const& remaining,
    bool toCover,
    beast::Journal j);

/**
 * Recover a defaulted Loan's claims from payer: the loanRecoveryCredits to
 * the Vault's available assets and the LoanBroker's sfCoverAvailable; each
 * claim falls by what it receives, and every send goes through loanLineSend.
 * A payer that is the LoanBroker pseudo-account pays from the Loan's
 * collateral, and what of it the Vault cannot take goes to sfCoverAvailable
 * while sfRecoveryCover is positive. Once both claims are 0, or when that
 * payer leaves collateral, the remaining collateral goes to the Borrower
 * through loanSettleSetOffRemainder or loanReturnCollateral.
 *
 * @param view Ledger to apply to.
 * @param loan The defaulted Loan; updated.
 * @param vault The LoanBroker's Vault; updated.
 * @param broker The Loan's LoanBroker; updated.
 * @param payer The liquidator, or the LoanBroker pseudo-account.
 * @param credits The loanRecoveryCredits of the repayment.
 * @param j Journal.
 * @return tesSUCCESS, or the first Vault write or accountSend failure.
 */
[[nodiscard]] TER
loanMakeRecoveryPayment(
    ApplyView& view,
    SLE::Ref loan,
    SLE::Ref vault,
    SLE::Ref broker,
    AccountID const& payer,
    LoanRecoveryCredits const& credits,
    beast::Journal j);

}  // namespace xrpl
