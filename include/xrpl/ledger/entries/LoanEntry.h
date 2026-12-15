#pragma once

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>

namespace xrpl {

// Defined in <xrpl/ledger/helpers/LendingHelpers.h>, which includes this
// header; include that header to call state().
struct LoanState;

template <typename ViewT>
class LoanEntry : public SLEBase<ViewT, ltLOAN>
{
public:
    using Base = SLEBase<ViewT, ltLOAN>;

    // Inherit base constructors: adopt an existing SLE, or resolve one from a
    // Keylet against the view.
    using Base::Base;

    explicit LoanEntry(
        UInt256 const& loanBrokerID,
        SeqProxy const& loanSeq,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::loan(loanBrokerID, loanSeq), view, j)
    {
    }

    explicit LoanEntry(
        UInt256 const& loanID,
        Base::ViewRefType view,
        beast::Journal j = beast::Journal{beast::Journal::getNullSink()})
        : Base(keylet::loan(loanID), view, j)
    {
    }

    /**
     * @brief Build a LoanState from the three tracked fields: TotalValueOutstanding,
     * PrincipalOutstanding, and ManagementFeeOutstanding. The Loan ledger object always holds
     * rounded values.
     *
     * @note Include <xrpl/ledger/helpers/LendingHelpers.h> to call this function.
     *
     * @return The loan's state.
     */
    [[nodiscard]] LoanState
    state() const;

    /**
     * @brief Check whether the loan's next payment is late, per protocol rules.
     *
     * The boundary depends on the fixCleanup3_4_0 amendment. With it, the due date must be
     * strictly in the past. Without it, the exact due-date instant also counts as late.
     *
     * @return True if the next payment is late, false otherwise.
     */
    [[nodiscard]] bool
    isPaymentLate() const;

    /**
     * @brief The Vault's exposure to this loan under instant interest recognition
     * (pre-LendingProtocolV1_1). LoanManage uses it to impair, unimpair, and default the loan.
     *
     * XLS-66 section 3.2.3.2 defines the default amount as
     * DefaultAmount = Loan.PrincipalOutstanding + Loan.InterestOutstanding. This equals
     * Loan.TotalValueOutstanding - Loan.ManagementFeeOutstanding.
     *
     * @return The Vault's exposure to this loan.
     */
    [[nodiscard]] Number
    vaultExposureInstantRecognition() const
    {
        return this->sleRef().at(sfTotalValueOutstanding) -
            this->sleRef().at(sfManagementFeeOutstanding);
    }

    /**
     * @brief The Vault's exposure to this loan under the cash-basis recognition model
     * (LendingProtocolV1_1). The exposure is the principal only:
     * DefaultAmount = Loan.PrincipalOutstanding.
     *
     * @return The Vault's exposure to this loan.
     */
    [[nodiscard]] Number
    vaultExposureCashBasis() const
    {
        return this->sleRef().at(sfPrincipalOutstanding);
    }
};

using LoanEntryR = LoanEntry<ReadView>;
using LoanEntryW = LoanEntry<ApplyView>;

}  // namespace xrpl
