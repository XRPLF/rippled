#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <expected>
#include <optional>

namespace xrpl {

class LoanPay : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit LoanPay(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    static NotTEC
    preflight(PreflightContext const& ctx);

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

    static TER
    preclaim(PreclaimContext const& ctx);

    /**
     * Where a payment's broker fee goes, and the Loan and Vault values the
     * payment's accounting needs from before the payment is computed.
     */
    struct PaymentSetup
    {
        // The LoanBroker owner, or the LoanBroker pseudo-account when the fee goes into cover.
        AccountID brokerPayee;

        // The fee goes to the LoanBroker owner.
        bool sendBrokerFeeToOwner = false;

        // The Loan's scheduled interest, on a FixedPrecision Vault; 0 otherwise.
        Number scheduledInterestBefore;

        // The Vault's live exponent.
        int vaultScale = 0;

        // The Vault recognizes interest by its clock (VaultContinuousAccrual).
        bool accrualVault = false;

        // On an accrual Vault, the Loan's accrual rate before the payment.
        Number rateBefore;

        // On an accrual Vault, the Loan's interest outstanding before the payment.
        Number interestOutstandingBefore;

        // For a set-off, the exponent of the last digit of the LoanBroker
        // pseudo-account's holding the payment is paid from.
        std::optional<int> payerExponent = std::nullopt;
    };

    /**
     * What a payment credits, after rounding, and moves from the payer.
     */
    struct PaymentCredits
    {
        // Credited to the Vault pseudo-account.
        STAmount toVault;

        // Paid to the broker fee payee.
        Number toBroker;
    };

    /**
     * Prepare a payment on a Loan before its parts are computed: choose the
     * broker fee payee and unimpair the Loan.
     *
     * @param view Ledger to apply to.
     * @param loanSle The Loan; unimpaired when impaired.
     * @param brokerSle The Loan's LoanBroker.
     * @param vaultSle The LoanBroker's Vault; its unrealized loss is reversed.
     * @param j Journal.
     * @return The setup; the checkDeepFrozen code when the fee goes into a
     *     deep-frozen pseudo-account; the unimpairLoan failure.
     */
    [[nodiscard]] static std::expected<PaymentSetup, TER>
    preparePayment(
        ApplyView& view,
        SLE::Ref loanSle,
        SLE::Ref brokerSle,
        SLE::Ref vaultSle,
        beast::Journal j);

    /**
     * The credits of a payment whose parts are already applied to the Loan:
     * the Vault's principal and interest and the broker fee, each rounded down
     * to the grid its balance takes after the credit.
     *
     * @param setup The preparePayment result for this payment.
     * @param vaultSle The LoanBroker's Vault, before the payment's credit.
     * @param brokerSle The Loan's LoanBroker, before the payment's credit.
     * @param parts The parts the payment applied to the Loan.
     * @return The credits settlePayment applies.
     */
    [[nodiscard]] static PaymentCredits
    paymentCredits(
        PaymentSetup const& setup,
        SLE::ConstRef vaultSle,
        SLE::ConstRef brokerSle,
        LoanPaymentParts const& parts);

    /**
     * Apply a payment whose parts are already applied to the Loan: the
     * LoanBroker and Vault changes, the sends of credits from payer to the
     * Vault pseudo-account and the fee payee, and the fund conservation checks.
     *
     * @param ctx View and transaction being applied.
     * @param setup The preparePayment result for this payment.
     * @param credits The paymentCredits of this payment.
     * @param payer Account the funds come from.
     * @param amount The most the payment may move.
     * @param loanSle The Loan; updated.
     * @param brokerSle The Loan's LoanBroker; updated.
     * @param vaultSle The LoanBroker's Vault; updated.
     * @param parts The parts the payment applied to the Loan.
     * @param j Journal.
     * @return tesSUCCESS; tecPRECISION_LOSS when the Vault credit rounds to
     *     nothing on a payment that leaves the Loan open; a send failure.
     */
    [[nodiscard]] static TER
    settlePayment(
        ApplyViewContext ctx,
        PaymentSetup const& setup,
        PaymentCredits const& credits,
        AccountID const& payer,
        STAmount const& amount,
        SLE::Ref loanSle,
        SLE::Ref brokerSle,
        SLE::Ref vaultSle,
        LoanPaymentParts const& parts,
        beast::Journal j);

    TER
    doApply() override;

    void
    visitInvariantEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after) override;

    [[nodiscard]] bool
    finalizeInvariants(
        STTx const& tx,
        TER result,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) override;
};

//------------------------------------------------------------------------------

}  // namespace xrpl
