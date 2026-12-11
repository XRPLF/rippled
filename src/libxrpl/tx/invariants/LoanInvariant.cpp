#include <xrpl/tx/invariants/LoanInvariant.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STNumber.h>  // IWYU pragma: keep
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

namespace xrpl {

void
ValidLoan::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    // Classify here, but leave the decision about which checks apply to
    // finalize(), which is the only place that can see the Rules.
    if (after->getType() == ltLOAN)
    {
        if (isDelete)
        {
            deletedLoans_.emplace_back(before, after);
        }
        else
        {
            loans_.emplace_back(before, after);
        }
    }

    if (after->getType() == ltVAULT || after->getType() == ltLOAN_BROKER)
        vaultsAndBrokers_.emplace_back(before, isDelete ? nullptr : after);
}

namespace {

// The sfRecoveryVault and sfRecoveryCover of a Loan, each 0 when absent.
std::pair<Number, Number>
recoveryClaims(SLE const& loan)
{
    return {loan[~sfRecoveryVault].value_or(Number{}), loan[~sfRecoveryCover].value_or(Number{})};
}

// Whether a recovery credit matches the fall in its claim: a claim cleared to 0 may fall by more
// than it credits, and one still owed by at most unit more.
bool
creditMatchesClaim(
    Number const& credit,
    Number const& fall,
    Number const& claimAfter,
    Number const& unit = Number{})
{
    if (claimAfter == beast::kZero)
        return credit >= beast::kZero && credit <= fall;
    return credit <= fall && fall - credit <= unit;
}

}  // namespace

/* Invariant 7 is checked on every Loan, 6 on a Loan that was or becomes defaulted, and 9 on a
 * defaulted Loan a liquidation repays. A Loan whose LoanBroker or Vault is missing passes 6 and 9.
 */
bool
ValidLoan::finalizeCollateral(
    STTx const& tx,
    SLE::const_pointer const& before,
    SLE::const_pointer const& after,
    ReadView const& view,
    beast::Journal const& j) const
{
    std::optional<STAmount> const collateral = after->at(~sfCollateralAmount);
    bool const holdsCollateral = collateral && *collateral > beast::kZero;

    if (after->isFieldPresent(sfMarginCallTime) &&
        (!holdsCollateral || after->at(sfPaymentRemaining) == 0 || after->isFlag(lsfLoanDefault)))
    {
        JLOG(j.fatal()) << "Invariant failed: Loan margin call on a repaid or defaulted Loan or "
                           "one without collateral";
        return false;
    }

    if (!before)
        return true;
    auto const [vaultClaim, coverClaim] = recoveryClaims(*after);

    if (!before->isFlag(lsfLoanDefault))
    {
        if (!after->isFlag(lsfLoanDefault) || !holdsCollateral)
            return true;
        auto const broker = view.read(keylet::loanBroker(after->at(sfLoanBrokerID)));
        auto const vault = broker ? view.read(keylet::vault(broker->at(sfVaultID))) : nullptr;
        // Collateral in the vault asset may pay both claims at default and stay when the
        // Borrower cannot receive the surplus.
        if (vault && collateral->asset() != Asset{vault->at(sfAsset)} &&
            vaultClaim + coverClaim <= beast::kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: defaulted Loan holds collateral without "
                               "recovery claims";
            return false;
        }
        return true;
    }

    auto const [vaultClaimBefore, coverClaimBefore] = recoveryClaims(*before);
    if (vaultClaim > vaultClaimBefore || coverClaim > coverClaimBefore)
    {
        JLOG(j.fatal()) << "Invariant failed: Loan recovery claim increased";
        return false;
    }
    if (coverClaim < coverClaimBefore && vaultClaim != beast::kZero)
    {
        JLOG(j.fatal()) << "Invariant failed: Loan cover recovery claim fell before the vault's";
        return false;
    }

    if (tx.getTxnType() != ttLOAN_PAY || !tx.isFlag(tfLoanLiquidate))
        return true;
    auto const change = [&](SLE const& entry, SF_NUMBER const& field) {
        for (auto const& [was, is] : vaultsAndBrokers_)
        {
            if (was && was->key() == entry.key())
                return Number{entry.at(field)} - Number{was->at(field)};
        }
        return Number{};
    };
    auto const broker = view.read(keylet::loanBroker(after->at(sfLoanBrokerID)));
    auto const vault = broker ? view.read(keylet::vault(broker->at(sfVaultID))) : nullptr;
    if (!vault)
        return true;
    // AssetsAvailable and the cover store 16 digits of an IOU, so a credit may fall short of its
    // claim's fall by one unit of its last digit.
    Asset const asset = vault->at(sfAsset);
    Number vaultUnit;
    Number coverUnit;
    if (!asset.integral())
    {
        vaultUnit = Number{1, STAmount{asset, vault->at(sfAssetsAvailable)}.exponent()};
        coverUnit = Number{1, STAmount{asset, broker->at(sfCoverAvailable)}.exponent()};
    }
    if (!creditMatchesClaim(
            change(*vault, sfAssetsAvailable),
            vaultClaimBefore - vaultClaim,
            vaultClaim,
            vaultUnit) ||
        !creditMatchesClaim(
            change(*broker, sfCoverAvailable),
            coverClaimBefore - coverClaim,
            coverClaim,
            coverUnit))
    {
        JLOG(j.fatal()) << "Invariant failed: recovery credit differs from the fall in its claim";
        return false;
    }
    return true;
}

bool
ValidLoan::finalize(
    STTx const& tx,
    TER const result,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    // Loans will not exist on ledger if the Lending Protocol amendment
    // is not enabled, so there's no need to check it.

    auto const txType = tx.getTxnType();
    bool const lpV11Enabled = view.rules().enabled(featureLendingProtocolV1_1);

    // Without featureLendingProtocolV1_1 an erased Loan is subject to the same
    // per-entry checks as any modified Loan. From V1_1 onward it is only subject
    // to the ttLOAN_DELETE check below.
    if (!lpV11Enabled)
        loans_.insert(loans_.end(), deletedLoans_.begin(), deletedLoans_.end());

    bool const collateralMove = txType == ttLOAN_PAY &&
        (tx.isFlag(tfLoanCollateralDeposit) || tx.isFlag(tfLoanCollateralWithdraw));
    if (collateralMove && std::ranges::any_of(vaultsAndBrokers_, [](auto const& entry) {
            auto const& [before, after] = entry;
            return !before || !after || *before != *after;
        }))
    {
        JLOG(j.fatal()) << "Invariant failed: collateral deposit or withdrawal changed a Vault "
                           "or LoanBroker";
        return false;
    }

    // Ledger entry validation checks.
    for (auto const& [before, after] : loans_)
    {
        if (!finalizeCollateral(tx, before, after, view, j))
            return false;

        // A closed-ended vault must not accept a loan whose final scheduled payment falls fewer
        // than kLoanRedemptionBuffer seconds before the vault's RedemptionDate. This mirrors the
        // LoanSet::preclaim gate and only fires on loan creation; once the loan exists, its
        // StartDate / PaymentInterval are immutable and PaymentRemaining only decreases, so the
        // bound is preserved.
        if (!before && isTesSuccess(result))
        {
            auto const broker = view.read(keylet::loanBroker(after->at(sfLoanBrokerID)));
            if (broker)
            {
                auto const vault = view.read(keylet::vault(broker->at(sfVaultID)));
                // We don't check for LendingProtocolV1_1 amendment because a ClosedEnded Vault will
                // not exist without the amendment enabled
                if (vault && getVaultKind(vault) == VaultKind::ClosedEnded)
                {
                    std::uint32_t const startDate = after->at(sfStartDate);
                    std::uint32_t const interval = after->at(sfPaymentInterval);
                    std::uint32_t const remaining = after->at(sfPaymentRemaining);
                    std::uint32_t const redemption = vault->at(sfRedemptionDate);
                    if (std::uint64_t{startDate} + (std::uint64_t{interval} * remaining) +
                            kLoanRedemptionBuffer >
                        redemption)
                    {
                        JLOG(j.fatal()) << "Invariant failed: closed-ended loan final payment "
                                           "must precede RedemptionDate by at least "
                                           "kLoanRedemptionBuffer";
                        return false;
                    }
                }
            }
        }

        // https://github.com/Tapanito/XRPL-Standards/blob/xls-66-lending-protocol/XLS-0066d-lending-protocol/README.md#3223-invariants
        // If `Loan.PaymentRemaining = 0` then the loan MUST be fully paid off
        if (after->at(sfPaymentRemaining) == 0 &&
            (after->at(sfTotalValueOutstanding) != beast::kZero ||
             after->at(sfPrincipalOutstanding) != beast::kZero ||
             after->at(sfManagementFeeOutstanding) != beast::kZero))
        {
            JLOG(j.fatal()) << "Invariant failed: Loan with zero payments "
                               "remaining has not been paid off";
            return false;
        }
        // If `Loan.PaymentRemaining != 0` then the loan MUST NOT be fully paid
        // off
        if (after->at(sfPaymentRemaining) != 0 &&
            after->at(sfTotalValueOutstanding) == beast::kZero &&
            after->at(sfPrincipalOutstanding) == beast::kZero &&
            after->at(sfManagementFeeOutstanding) == beast::kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: Fully paid off Loan still has payments remaining";
            return false;
        }

        // From featureLendingProtocolV1_1 onwards this flag is immutable by way of
        // NoModifiedUnmodifiableFields.
        if (!lpV11Enabled && before &&
            (before->isFlag(lsfLoanOverpayment) != after->isFlag(lsfLoanOverpayment)))
        {
            JLOG(j.fatal()) << "Invariant failed: Loan Overpayment flag changed";
            return false;
        }
        // Must not be negative - STNumber
        for (auto const field : {
                 &sfLoanServiceFee,
                 &sfLatePaymentFee,
                 &sfClosePaymentFee,
                 &sfPrincipalOutstanding,
                 &sfTotalValueOutstanding,
                 &sfManagementFeeOutstanding,
             })
        {
            if (after->at(*field) < 0)
            {
                JLOG(j.fatal()) << "Invariant failed: " << field->getName() << " is negative ";
                return false;
            }
        }
        // Must be positive - STNumber
        for (auto const field : {
                 &sfPeriodicPayment,
             })
        {
            if (after->at(*field) <= 0)
            {
                JLOG(j.fatal()) << "Invariant failed: " << field->getName()
                                << " is zero or negative ";
                return false;
            }
        }
        if (lpV11Enabled)
        {
            // Only LoanSet may create a loan.
            if (!before && txType != ttLOAN_SET)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan created by a transaction "
                                   "other than LoanSet";
                return false;
            }

            if (after->at(sfPaymentRemaining) == 0 &&
                after->at(~sfNextPaymentDueDate).value_or(0) != 0)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan with zero payments must have zero next "
                                   "payment due date";
                return false;
            }

            if (before)
            {
                bool const wasImpaired = before->isFlag(lsfLoanImpaired);
                bool const isImpaired = after->isFlag(lsfLoanImpaired);
                bool const wasDefaulted = before->isFlag(lsfLoanDefault);
                bool const isDefaulted = after->isFlag(lsfLoanDefault);

                if (wasImpaired != isImpaired && txType != ttLOAN_MANAGE && txType != ttLOAN_PAY)
                {
                    JLOG(j.fatal()) << "Invariant failed: lsfLoanImpaired changed "
                                       "outside LoanManage or LoanPay";
                    return false;
                }
                if (wasDefaulted != isDefaulted && txType != ttLOAN_MANAGE)
                {
                    JLOG(j.fatal()) << "Invariant failed: lsfLoanDefault changed "
                                       "outside LoanManage";
                    return false;
                }
            }

            // A loan must reference a live loan broker, and that broker must
            // reference a live vault; otherwise the loan is orphaned and its
            // balances have no counterparty on the ledger.
            auto const brokerSle = view.read(keylet::loanBroker(after->at(sfLoanBrokerID)));
            if (!brokerSle)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan broker does not exist";
                return false;
            }
            auto const vaultSle = view.read(keylet::vault(brokerSle->at(sfVaultID)));
            if (!vaultSle)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan broker vault does not exist";
                return false;
            }

            // Interest due (the total value owed less principal and management fee)
            // must never be negative. TotalValueOutstanding, PrincipalOutstanding and
            // ManagementFeeOutstanding are each independently rounded to sfLoanScale
            // by the accounting code, so their difference can carry one unit of
            // quantization noise even when the underlying flow is correct. Absorb
            // one unit at that scale, matching the pattern used in ValidVault.
            auto const interestDue = after->at(sfTotalValueOutstanding) -
                after->at(sfPrincipalOutstanding) - after->at(sfManagementFeeOutstanding);

            // Only IOU amounts can accumulate STAmount quantization noise. For integral-domain
            // assets (XRP/MPT) enforce the boundary strictly.
            bool const integral = Asset{vaultSle->at(sfAsset)}.integral();

            Number const tolerance = integral ? Number{} : Number{-1, after->at(sfLoanScale)};
            if (interestDue < tolerance)
            {
                JLOG(j.fatal()) << "Invariant failed: Loan interest due is negative";
                return false;
            }

            // Transaction success post-conditions. A successful loan pay makes at least
            // one scheduled payment, so a loan left with payments still outstanding
            // must show that payment in its balance and schedule. A payment that clears
            // the loan outright instead drives PaymentRemaining to zero, which the
            // fully-paid-off and zero due-date checks above pin.
            //
            // PrincipalOutstanding may stay put on a non-final pay: at integer
            // scale, fixCleanup3_2_0 rounds principal up so a fractional
            // amortization step does not reduce it. Interest (TVO) still falls.
            // Neither balance may grow: a payment never adds to what is owed,
            // since late-payment penalties are charged in the same transaction
            // rather than tracked in TotalValueOutstanding.
            if (isTesSuccess(result) && txType == ttLOAN_PAY && !collateralMove)
            {
                bool const liquidation = tx.isFlag(tfLoanLiquidate);
                if (after->at(sfPaymentRemaining) != 0)
                {
                    if (after->at(sfPrincipalOutstanding) > before->at(sfPrincipalOutstanding))
                    {
                        JLOG(j.fatal()) << "Invariant failed: loan pay must not increase "
                                           "PrincipalOutstanding on a non-full-repayment";
                        return false;
                    }
                    if (after->at(sfTotalValueOutstanding) > before->at(sfTotalValueOutstanding))
                    {
                        JLOG(j.fatal()) << "Invariant failed: loan pay must not increase "
                                           "TotalValueOutstanding on a non-full-repayment";
                        return false;
                    }
                    if (after->at(sfPrincipalOutstanding) == before->at(sfPrincipalOutstanding) &&
                        after->at(sfTotalValueOutstanding) == before->at(sfTotalValueOutstanding))
                    {
                        JLOG(j.fatal()) << "Invariant failed: loan pay must decrease "
                                           "PrincipalOutstanding or TotalValueOutstanding "
                                           "on a non-full-repayment";
                        return false;
                    }
                    // A liquidation may only reduce principal, making no scheduled payment.
                    if (!liquidation &&
                        after->at(sfPaymentRemaining) >= before->at(sfPaymentRemaining))
                    {
                        JLOG(j.fatal()) << "Invariant failed: loan pay must decrease "
                                           "PaymentRemaining on a non-full-repayment";
                        return false;
                    }

                    std::uint32_t const beforeDue = before->at(~sfNextPaymentDueDate).value_or(0);
                    std::uint32_t const afterDue = after->at(~sfNextPaymentDueDate).value_or(0);
                    std::uint32_t const interval = after->at(sfPaymentInterval);
                    if (!liquidation &&
                        (afterDue <= beforeDue || interval == 0 ||
                         (afterDue - beforeDue) % interval != 0))
                    {
                        JLOG(j.fatal()) << "Invariant failed: loan pay must advance "
                                           "NextPaymentDueDate by a positive multiple of "
                                           "PaymentInterval on a non-full-repayment";
                        return false;
                    }
                }
            }
        }
    }

    // Only LoanDelete may delete a loan.
    if (lpV11Enabled && txType != ttLOAN_DELETE && !deletedLoans_.empty())
    {
        JLOG(j.fatal()) << "Invariant failed: Loan deleted by a transaction "
                           "other than LoanDelete";
        return false;
    }
    return true;
}

void
ValidLease::visitEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after)
{
    auto const& entry = after ? after : before;
    if (!entry)
        return;  // LCOV_EXCL_LINE
    SLE::const_pointer const afterKept = isDelete ? SLE::const_pointer{} : after;

    if (entry->getType() == ltACCOUNT_ROOT)
    {
        if (entry->isFieldPresent(sfLoanID))
        {
            leaseAccounts_.emplace_back(before, afterKept);
        }
        else if (
            afterKept && afterKept->isFieldPresent(sfSponsor) &&
            (!before || before->at(~sfSponsor) != afterKept->at(~sfSponsor)))
        {
            sponsorChanges_.emplace_back(before, afterKept);
        }
        return;
    }

    if (entry->getType() == ltLOAN &&
        ((before && before->isFlag(lsfLoanLease)) || (after && after->isFlag(lsfLoanLease))))
        leaseLoans_.emplace_back(before, afterKept);
}

bool
ValidLease::finalize(
    STTx const& tx,
    TER const,
    XRPAmount const,
    ReadView const& view,
    beast::Journal const& j)
{
    if (!view.rules().enabled(featureAccountLeasing))
    {
        if (leaseAccounts_.empty() && leaseLoans_.empty())
            return true;
        JLOG(j.fatal()) << "Invariant failed: lease entry changed without AccountLeasing";
        return false;
    }

    auto const txType = tx.getTxnType();

    for (auto const& [before, after] : leaseAccounts_)
    {
        if (!after)
            continue;  // checked through its loan below

        auto const loan = view.read(keylet::loan(after->at(sfLoanID)));
        if (!loan || !loan->isFlag(lsfLoanLease) ||
            loan->at(~sfAccount) != after->getAccountID(sfAccount))
        {
            JLOG(j.fatal()) << "Invariant failed: lease account without its lease loan";
            return false;
        }

        // XRP leaves a lease account only from Free, measured at the current
        // base reserve after the transaction's own change of the count; a fee
        // vote alone lowers no balance and raises no count, so it breaks
        // neither rule.
        XRPAmount const balance = after->at(sfBalance).value().xrp();
        std::uint32_t const count = after->at(sfSponsoringAccountCount);
        XRPAmount const locked = view.fees().accountReserve(0, count);
        if (before)
        {
            XRPAmount const balanceBefore = before->at(sfBalance).value().xrp();
            std::uint32_t const countBefore = before->at(sfSponsoringAccountCount);
            if (balance < std::min(balanceBefore, locked))
            {
                JLOG(j.fatal()) << "Invariant failed: lease account paid out more than "
                                   "its free XRP";
                return false;
            }
            if (count > countBefore &&
                (txType != ttPAYMENT || count != countBefore + 1 || balance != balanceBefore ||
                 balance < locked))
            {
                JLOG(j.fatal()) << "Invariant failed: lease account sponsors an account "
                                   "it cannot carry";
                return false;
            }
        }

        if (after->at(sfOwnerCount) != 0 || after->isFieldPresent(sfSponsor) ||
            after->isFieldPresent(sfSponsoringOwnerCount) ||
            after->isFieldPresent(sfSponsoredOwnerCount) ||
            view.exists(keylet::ownerDir(after->getAccountID(sfAccount))))
        {
            JLOG(j.fatal()) << "Invariant failed: lease account owns objects or is sponsored";
            return false;
        }

        bool const isTakeover = txType == ttSPONSORSHIP_TRANSFER &&
            tx.isFlag(tfSponsorshipReassign) && !tx.isFieldPresent(sfSponsor);
        if (before && before->at(sfBalance) != after->at(sfBalance) && txType != ttLOAN_SET &&
            txType != ttLOAN_PAY && txType != ttLOAN_MANAGE && txType != ttLOAN_DELETE &&
            !isTakeover)
        {
            JLOG(j.fatal()) << "Invariant failed: lease account balance changed by a "
                               "transaction that may not move it";
            return false;
        }
    }

    for (auto const& [before, after] : leaseLoans_)
    {
        if (!after)
        {
            auto const leaseID = before->at(~sfAccount);
            if (leaseID && view.exists(keylet::account(*leaseID)))
            {
                JLOG(j.fatal()) << "Invariant failed: lease loan deleted without its "
                                   "lease account";
                return false;
            }
            continue;
        }

        if (before &&
            (before->isFlag(lsfLoanLease) != after->isFlag(lsfLoanLease) ||
             before->at(~sfAccount) != after->at(~sfAccount)))
        {
            JLOG(j.fatal()) << "Invariant failed: lease loan terms changed";
            return false;
        }

        if (!after->isFlag(lsfLoanDefault) &&
            (after->at(sfLeaseClaimVault) != beast::kZero ||
             after->at(sfLeaseClaimCover) != beast::kZero))
        {
            JLOG(j.fatal()) << "Invariant failed: lease claims set on a loan that is not "
                               "defaulted";
            return false;
        }

        if (after->at(sfLeaseClaimVault) < beast::kZero ||
            after->at(sfLeaseClaimCover) < beast::kZero)
        {
            JLOG(j.fatal()) << "Invariant failed: negative lease claim";
            return false;
        }
    }

    for (auto const& [before, after] : sponsorChanges_)
    {
        auto const sponsorSle = view.read(keylet::account(after->getAccountID(sfSponsor)));
        if (!sponsorSle || !sponsorSle->isFieldPresent(sfLoanID))
            continue;
        if (before || txType != ttPAYMENT)
        {
            JLOG(j.fatal()) << "Invariant failed: leased account created by a "
                               "transaction other than Payment";
            return false;
        }
    }

    return true;
}

}  // namespace xrpl
