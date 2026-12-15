#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/SLEBase.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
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

    // Returns true if the loan's next payment is late per protocol rules. The
    // boundary is amendment-gated: with fixCleanup3_4_0 the due date must be
    // strictly in the past, otherwise the exact due-date instant counts as late.
    [[nodiscard]] bool
    isPaymentLate() const;
};

using LoanEntryR = LoanEntry<ReadView>;
using LoanEntryW = LoanEntry<ApplyView>;

}  // namespace xrpl
