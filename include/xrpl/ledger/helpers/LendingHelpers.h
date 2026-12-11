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
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/LedgerFormats.h>  // IWYU pragma: keep
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/Units.h>

#include <concepts>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace xrpl {

/**
 * Runs a lending computation and returns its result, or `std::nullopt` if a
 * value it builds is too large for the asset.
 *
 * Such a value throws `AmountOutOfRange` or `std::overflow_error`, depending
 * on which check it reaches first. See `AmountOutOfRange`. Any other exception
 * passes through. `std::overflow_error` also covers a `Number` computation
 * that overflows on its own, so use this only where that should get the same
 * result code.
 *
 * Without fixLendingProtocolV1_2 both exceptions pass through, as before the
 * amendment.
 *
 * @param rules The rules of the ledger the transaction applies to.
 * @param compute The computation to run. It takes no arguments and returns a
 *                value.
 *
 * @return The result of `compute`, or `std::nullopt` if it threw one of the
 *         two exceptions while fixLendingProtocolV1_2 is enabled.
 */
template <std::invocable Compute>
    requires(!std::is_void_v<std::invoke_result_t<Compute>>)
[[nodiscard]] std::optional<std::invoke_result_t<Compute>>
computeIfRepresentable(Rules const& rules, Compute&& compute)
{
    if (!rules.enabled(fixLendingProtocolV1_2))
        return std::invoke(std::forward<Compute>(compute));

    try
    {
        return std::invoke(std::forward<Compute>(compute));
    }
    catch (AmountOutOfRange const&)
    {
        return std::nullopt;
    }
    catch (std::overflow_error const&)
    {
        return std::nullopt;
    }
}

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
 * check enforces (see getVaultOpenLimit for the other uncapped inflows). Once that happens, every
 * subsequent LoanBrokerCoverDeposit returns tecLIMIT_EXCEEDED until the owner withdraws cover back
 * under the limit; LoanBrokerCoverWithdraw and LoanBrokerCoverClawback are unaffected.
 *
 * The check runs before the depositor's balance is looked at, so CoverAvailable
 * plus the amount can pass the largest amount an XRP or MPT asset is able to
 * hold. Post-fixLendingProtocolV1_2 such an inflow is rejected with
 * tecLIMIT_EXCEEDED. Before it, AmountOutOfRange or std::overflow_error is
 * thrown.
 *
 * @param rules The rules of the ledger the transaction applies to.
 * @param vault The vault SLE.
 * @param broker The LoanBroker SLE.
 * @param amount The inflow to check. Must be in the Vault's asset and not
 *               negative.
 */
[[nodiscard]] TER
checkOptionalBrokerCoverInflow(
    Rules const& rules,
    SLE::ConstRef vault,
    SLE::ConstRef broker,
    STAmount const& amount);

// Lending protocol has dependencies, so capture them here.
bool
checkLendingProtocolDependencies(Rules const& rules, STTx const& tx);

/**
 * The LoanBroker that a Loan belongs to, and the Vault that this LoanBroker lends from.
 */
struct LoanBrokerAndVault
{
    SLE::const_pointer broker;
    SLE::const_pointer vault;
};

/**
 * Reads the LoanBroker of a Loan and the Vault of that LoanBroker.
 *
 * @param view Ledger view to read the two entries from.
 * @param loanSle The Loan ledger entry.
 * @return The two entries. Each one is null when it cannot be found.
 */
[[nodiscard]] LoanBrokerAndVault
readLoanBrokerAndVault(ReadView const& view, SLE::ConstRef loanSle);

/**
 * The MPT whose issuance counts the Loans of a Vault in sfReferenceCount.
 *
 * A Loan is counted when fixLendingProtocolV1_2 is enabled, its Vault is FixedPrecision and
 * the Vault's asset is an MPT. LoanSet adds the reference, the LoanPay that pays the Loan
 * off or the LoanManage that defaults it releases the reference, and
 * ValidMPTIssuanceReferenceCount checks both. All of them decide with this function, so
 * that a Loan is released exactly when it was counted.
 *
 * This relies on every Loan of a FixedPrecision Vault being created with
 * fixLendingProtocolV1_2 enabled. A FixedPrecision Vault needs that amendment or
 * featureLendingProtocolV1_3 (see getVaultDefaultVersion), so featureLendingProtocolV1_3,
 * or any later amendment that creates FixedPrecision Vaults, must not be enabled before
 * fixLendingProtocolV1_2. A Loan of a Legacy or CashBasis Vault is never counted,
 * whenever it was created.
 *
 * @param rules The active ledger rules.
 * @param vaultSle The Vault that the Loan's LoanBroker lends from.
 * @return The Vault's MPT if its Loans are counted, otherwise nullopt.
 */
[[nodiscard]] std::optional<MPTIssue>
loanCountedIssue(Rules const& rules, SLE::ConstRef vaultSle);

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
    Rules const& rules,
    Asset const& asset,
    Number const& interest,
    TenthBips32 managementFeeRate,
    std::int32_t scale);

// With fixLendingProtocolV1_2 enabled in rules, the interest is evaluated rounding
// down, so the result is never above the exact value for the given inputs.
// computeFullPayment rounds it up to the loan scale. Its theoretical principal
// can be just above the exact one, so the payoff can still charge one unit more.
Number
computeFullPaymentInterest(
    Rules const& rules,
    Number const& theoreticalPrincipalOutstanding,
    Number const& periodicRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t paymentInterval,
    std::uint32_t prevPaymentDate,
    std::uint32_t startDate,
    TenthBips32 closeInterestRate);

// Returns true if the loan has a payment left and that payment is late. With
// fixCleanup3_4_0 the due date must be strictly in the past, otherwise the
// exact due-date instant counts as late.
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

/**
 * (1 + r)^n - 1 by binomial expansion; avoids cancellation near r = 0.
 * @deprecated Used only by computePowerMinusOneHybrid; remove with it.
 */
[[nodiscard]] Number
computePowerMinusOne(Number const& periodicRate, std::uint32_t paymentsRemaining);

/**
 * (1 + r)^n - 1 with the pre-fixLendingProtocolV1_2 evaluator.
 * @deprecated Replays pre-amendment state; remove once fixLendingProtocolV1_2 is canonical.
 */
[[nodiscard]] Number
computePowerMinusOneHybrid(Number const& periodicRate, std::uint32_t paymentsRemaining);

/**
 * (1 + r)^n - 1 in exact integer arithmetic, independent of the caller's rounding mode.
 * Relative error is below 2^-80 before conversion, so on the Large mantissa scale the result is
 * the nearest Number except within 2^-80 of a rounding boundary; the Small scale rounds twice.
 * Cost grows with r * n (intermediates have about 1.44 * r * n bits).
 * @param r The periodic rate. Must not be negative (asserted); a release build returns 0 for a
 *        negative r.
 * @param n The number of periods.
 * @return (1 + r)^n - 1: 0 when r == 0 or n == 0, and r itself when n == 1.
 * @throws std::overflow_error if r * n exceeds 75,000.
 */
[[nodiscard]] Number
computePowerMinusOneExact(Number const& r, std::uint32_t n);

[[nodiscard]] Number
computePaymentFactor(
    Rules const& rules,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining);

std::pair<Number, Number>
computeInterestAndFeeParts(
    Rules const& rules,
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

// Late interest charged once per overdue second over a catch-up of several late
// instalments: principalOutstanding for at most one paymentInterval, and
// principalRepaid (the principal this payment repays) for the rest.
Number
loanLatePaymentInterest(
    Number const& principalOutstanding,
    Number const& principalRepaid,
    TenthBips32 lateInterestRate,
    NetClock::time_point parentCloseTime,
    std::uint32_t nextPaymentDueDate,
    std::uint32_t paymentInterval);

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

/**
 * Scheduled TotalValueOutstanding: periodicPayment * paymentsRemaining on loanScale,
 * rounded as LoanSet does (upward with interest, to nearest when periodicRate == 0).
 *
 * This is the value at a point in the payment schedule. A new loan's value comes from
 * computeLoanProperties instead: post-fixLendingProtocolV1_2 a zero-interest loan is worth its
 * principal, which this product can miss by a unit.
 *
 * @param asset The loan asset.
 * @param periodicPayment The unrounded payment due each period.
 * @param periodicRate The interest rate per period. Only selects the rounding: upward when it is
 *        not zero, to nearest when it is zero.
 * @param paymentsRemaining The number of payments left.
 * @param loanScale The exponent an IOU result is rounded to. XRP and MPT results are whole units.
 * @return The product, first rounded to an amount of the asset and then to loanScale, both in the
 *         rounding direction periodicRate selects.
 */
Number
scheduledValue(
    Asset const& asset,
    Number const& periodicPayment,
    Number const& periodicRate,
    std::uint32_t paymentsRemaining,
    std::int32_t loanScale);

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

/**
 * @brief Checks that a payment total is within the size limit for the asset.
 *
 * An IOU total must be below 10^(16 + loanScale), an MPT total at most kMaxMpTokenAmount, and an
 * XRP total at most kInitialXrp in drops.
 *
 * @param asset The loan asset. Selects the limit.
 * @param total The total to check, in units of the asset (drops for XRP).
 * @param loanScale The loan scale, an exponent. Only used for an IOU.
 * @return true if the total is within the limit.
 */
[[nodiscard]] bool
fitsAtLoanScale(Asset const& asset, Number const& total, std::int32_t loanScale);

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

}  // namespace xrpl
