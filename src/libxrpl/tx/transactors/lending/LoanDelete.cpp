#include <xrpl/tx/transactors/lending/LoanDelete.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>  // IWYU pragma: keep
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/ledger/helpers/AccountRootHelpers.h>
#include <xrpl/ledger/helpers/LeaseHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>  // IWYU pragma: keep
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <optional>

namespace xrpl {

bool
LoanDelete::checkExtraFeatures(PreflightContext const& ctx)
{
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

NotTEC
LoanDelete::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfLoanID] == beast::kZero)
        return temINVALID;

    return tesSUCCESS;
}

TER
LoanDelete::preclaim(PreclaimContext const& ctx)
{
    auto const& tx = ctx.tx;

    auto const account = tx[sfAccount];
    auto const loanID = tx[sfLoanID];

    auto const loanSle = ctx.view.read(keylet::loan(loanID));
    if (!loanSle)
    {
        JLOG(ctx.j.warn()) << "Loan does not exist.";
        return tecNO_ENTRY;
    }
    if (loanSle->at(sfPaymentRemaining) > 0)
    {
        JLOG(ctx.j.warn()) << "Active loan can not be deleted.";
        return tecHAS_OBLIGATIONS;
    }

    auto const loanBrokerID = loanSle->at(sfLoanBrokerID);
    auto const loanBrokerSle = ctx.view.read(keylet::loanBroker(loanBrokerID));
    if (!loanBrokerSle)  // LCOV_EXCL_LINE
    {
        // should be impossible
        return tecINTERNAL;  // LCOV_EXCL_LINE
    }
    if (loanBrokerSle->at(sfOwner) != account && loanSle->at(sfBorrower) != account)
    {
        JLOG(ctx.j.warn()) << "Account is not Loan Broker Owner or Loan Borrower.";
        return tecNO_PERMISSION;
    }

    if (isLeaseLoan(*loanSle))
    {
        auto const leaseSle =
            ctx.view.read(keylet::account(loanSle->at(~sfAccount).value_or(AccountID{})));
        if (!leaseSle)
            return tecINTERNAL;  // LCOV_EXCL_LINE
        if (leaseSle->at(sfSponsoringAccountCount) > 0)
        {
            JLOG(ctx.j.warn()) << "Lease loan still sponsors accounts.";
            return tecHAS_OBLIGATIONS;
        }
        if (loanSle->isFlag(lsfLoanDefault) && leaseSle->at(sfBalance).value() != beast::kZero)
        {
            JLOG(ctx.j.warn()) << "Defaulted lease loan still holds XRP to recover.";
            return tecHAS_OBLIGATIONS;
        }
    }

    // Collateral returns to the Borrower before deletion; a defaulted Loan keeps it while claims
    // remain, unless the pseudo-account's holding cannot send any of it to a recovery.
    std::optional<STAmount> const collateral = loanSle->at(~sfCollateralAmount);
    if (collateral && *collateral > beast::kZero)
    {
        if (loanSle->isFlag(lsfLoanDefault) && loanRecoveryClaims(loanSle) > beast::kZero)
        {
            if (loanLineMoveAmount(ctx.view, loanBrokerSle->at(sfAccount), *collateral, false) >
                beast::kZero)
            {
                JLOG(ctx.j.warn()) << "Defaulted loan holds collateral for its recovery.";
                return tecHAS_OBLIGATIONS;
            }
        }
        else if (!isTesSuccess(canReturnCollateral(
                     ctx.view,
                     loanBrokerSle->at(sfAccount),
                     loanSle->at(sfBorrower),
                     collateral->asset())))
        {
            JLOG(ctx.j.warn()) << "Borrower can not receive the collateral.";
            return tecNO_PERMISSION;
        }
    }

    return tesSUCCESS;
}

TER
LoanDelete::doApply()
{
    auto const& tx = ctx_.tx;
    auto& view = ctx_.view();

    auto const loanID = tx[sfLoanID];
    auto const loanSle = view.peek(keylet::loan(loanID));
    if (!loanSle)              // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const borrower = loanSle->at(sfBorrower);
    auto const borrowerSle = view.peek(keylet::account(borrower));
    if (!borrowerSle)          // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const brokerID = loanSle->at(sfLoanBrokerID);
    auto const brokerSle = view.peek(keylet::loanBroker(brokerID));
    if (!brokerSle)            // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const brokerPseudoAccount = brokerSle->at(sfAccount);

    auto const vaultSle = view.peek(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)             // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const vaultAsset = vaultSle->at(sfAsset);

    // Collateral no recovery can seize, which preclaim allows only while claims remain, is forgiven
    // to the pseudo-account's holding with the Loan, as a full return forgives what its last digit
    // keeps.
    if (!loanSle->isFlag(lsfLoanDefault) || loanRecoveryClaims(loanSle) == beast::kZero)
    {
        // loanReturnCollateral sends only after canReturnCollateral has passed, as preclaim
        // checked.
        // LCOV_EXCL_START
        if (auto const ter = loanReturnCollateral(view, loanSle, brokerSle, j_))
            return ter;
        // LCOV_EXCL_STOP
    }

    // The Loan is in both directories at the nodes it records.
    // LCOV_EXCL_START
    // Remove LoanID from Directory of the LoanBroker pseudo-account.
    if (!view.dirRemove(
            keylet::ownerDir(brokerPseudoAccount), loanSle->at(sfLoanBrokerNode), loanID, false))
        return tefBAD_LEDGER;
    // Remove LoanID from Directory of the Borrower.
    if (!view.dirRemove(keylet::ownerDir(borrower), loanSle->at(sfOwnerNode), loanID, false))
        return tefBAD_LEDGER;
    // LCOV_EXCL_STOP

    // A lease loan's lease account goes with it. A paid-off loan's lease XRP
    // belongs to the borrower; a defaulted one is empty (checked in preclaim).
    bool const isLease = isLeaseLoan(*loanSle);
    if (isLease)
    {
        auto const leaseID = loanSle->at(~sfAccount);
        if (!leaseID)
            return tefBAD_LEDGER;  // LCOV_EXCL_LINE
        auto const leaseSle = view.peek(keylet::account(*leaseID));
        if (!leaseSle)
            return tefBAD_LEDGER;  // LCOV_EXCL_LINE
        XRPAmount const balance = leaseSle->at(sfBalance).value().xrp();
        if (balance > beast::kZero)
        {
            if (auto const ter = accountSend(
                    view, *leaseID, borrower, STAmount{balance}, j_, {}, WaiveTransferFee::Yes);
                !isTesSuccess(ter))
                return ter;
        }
        if (leaseSle->at(sfBalance).value() != beast::kZero || leaseSle->at(sfOwnerCount) != 0 ||
            view.exists(keylet::ownerDir(*leaseID)))
            return tecHAS_OBLIGATIONS;  // LCOV_EXCL_LINE
        view.erase(leaseSle);
    }

    // Delete the Loan object
    view.erase(loanSle);

    // Decrement the LoanBroker's owner count.
    adjustLoanBrokerOwnerCount(view, brokerSle, -1, j_);

    // If there are no loans left, then any remaining debt must be forgiven,
    // because there is no other way to pay it back.
    if (brokerSle->at(sfOwnerCount) == 0)
    {
        auto debtTotalProxy = brokerSle->at(sfDebtTotal);
        if (*debtTotalProxy != beast::kZero)
        {
            XRPL_ASSERT_PARTS(
                roundToAsset(
                    vaultSle->at(sfAsset),
                    debtTotalProxy,
                    getVaultScale(vaultSle),
                    Number::RoundingMode::TowardsZero) == beast::kZero,
                "xrpl::LoanDelete::doApply",
                "last loan, remaining debt rounds to zero");
            debtTotalProxy = 0;
        }
    }
    // Decrement the borrower's owner count
    decreaseOwnerCountForObject(view, borrowerSle, loanSle, isLease ? 2 : 1, j_);

    associateAsset(*vaultSle, vaultAsset);

    return tesSUCCESS;
}

void
LoanDelete::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanDelete::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
