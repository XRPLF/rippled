#include <xrpl/tx/transactors/lending/LoanManage.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/LeaseHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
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
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <cstdint>
namespace xrpl {

bool
LoanManage::checkExtraFeatures(PreflightContext const& ctx)
{
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

std::uint32_t
LoanManage::getFlagsMask(PreflightContext const& ctx)
{
    // tfLoanLeaseRecover exists only with AccountLeasing.
    if (!ctx.rules.enabled(featureAccountLeasing))
        return tfLoanManageMask | tfLoanLeaseRecover;
    return tfLoanManageMask;
}

NotTEC
LoanManage::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfLoanID] == beast::kZero)
        return temINVALID;

    // Flags are mutually exclusive
    if (auto const flagField = ctx.tx[~sfFlags]; flagField && (*flagField != 0u))
    {
        auto const flags = *flagField & tfUniversalMask;
        if ((flags & (flags - 1)) != 0)
        {
            JLOG(ctx.j.warn()) << "LoanManage: Only one of tfLoanDefault, tfLoanImpair, "
                                  "tfLoanUnimpair or tfLoanLeaseRecover can be set.";
            return temINVALID_FLAG;
        }
    }

    return tesSUCCESS;
}

namespace {

// LoanManage with tfLoanLeaseRecover sends a defaulted lease loan's free XRP to
// the vault, the cover and the borrower. The protocol fixes every amount and
// the order, so any account may sign it.
[[nodiscard]] TER
preclaimLeaseRecover(PreclaimContext const& ctx, SLE const& loan)
{
    if (!isLeaseLoan(loan) || !loan.isFlag(lsfLoanDefault))
    {
        JLOG(ctx.j.warn()) << "Only a defaulted lease loan can be recovered.";
        return tecNO_PERMISSION;
    }
    auto const leaseSle = ctx.view.read(keylet::account(loan.at(~sfAccount).value_or(AccountID{})));
    if (!leaseSle)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    if (leaseFree(ctx.view, *leaseSle) == beast::kZero)
    {
        JLOG(ctx.j.warn()) << "The lease account holds no free XRP to recover.";
        return tecPRECISION_LOSS;
    }
    return tesSUCCESS;
}

}  // namespace

TER
LoanManage::preclaim(PreclaimContext const& ctx)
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
    if (tx.isFlag(tfLoanLeaseRecover))
        return preclaimLeaseRecover(ctx, *loanSle);
    // Impairment only allows certain transitions.
    // 1. Once it's in default, it can't be changed.
    // 2. It can get worse: unimpaired -> impaired -> default
    //      or unimpaired -> default
    // 3. It can get better: impaired -> unimpaired
    // 4. If it's in a state, it can't be put in that state again.
    if (loanSle->isFlag(lsfLoanDefault))
    {
        JLOG(ctx.j.warn()) << "Loan is in default. A defaulted loan can not be modified.";
        return tecNO_PERMISSION;
    }
    if (loanSle->isFlag(lsfLoanImpaired) && tx.isFlag(tfLoanImpair))
    {
        JLOG(ctx.j.warn()) << "Loan is impaired. A loan can not be impaired twice.";
        return tecNO_PERMISSION;
    }
    if (!(loanSle->isFlag(lsfLoanImpaired) || loanSle->isFlag(lsfLoanDefault)) &&
        tx.isFlag(tfLoanUnimpair))
    {
        JLOG(ctx.j.warn()) << "Loan is unimpaired. Can not be unimpaired again.";
        return tecNO_PERMISSION;
    }
    if (loanSle->at(sfPaymentRemaining) == 0)
    {
        JLOG(ctx.j.warn()) << "Loan is fully paid. A loan can not be modified "
                              "after it is fully paid.";
        return tecNO_PERMISSION;
    }
    if (tx.isFlag(tfLoanDefault) &&
        !hasExpired(
            ctx.view,
            loanSle->at(sfNextPaymentDueDate) + loanSle->at(sfGracePeriod),
            ctx.view.rules().enabled(fixCleanup3_4_0) ? ExpiryComparison::Exclusive
                                                      : ExpiryComparison::Inclusive))
    {
        JLOG(ctx.j.warn()) << "A loan can not be defaulted before the next payment due date.";
        return tecTOO_SOON;
    }

    auto const loanBrokerID = loanSle->at(sfLoanBrokerID);
    auto const loanBrokerSle = ctx.view.read(keylet::loanBroker(loanBrokerID));
    if (!loanBrokerSle)
    {
        // should be impossible
        return tecINTERNAL;  // LCOV_EXCL_LINE
    }
    if (loanBrokerSle->at(sfOwner) != account)
    {
        JLOG(ctx.j.warn()) << "LoanBroker for Loan does not belong to the account. LoanManage "
                              "can only be submitted by the Loan Broker.";
        return tecNO_PERMISSION;
    }

    return tesSUCCESS;
}

STAmount
LoanManage::calculateDefaultCover(SLE::Ref loanSle, SLE::Ref brokerSle, SLE::Ref vaultSle)
{
    auto const vaultAsset = vaultSle->at(sfAsset);

    Number const principalOutstanding = loanSle->at(sfPrincipalOutstanding);

    TenthBips32 const coverRateMinimum{brokerSle->at(sfCoverRateMinimum)};
    TenthBips32 const coverRateLiquidation{brokerSle->at(sfCoverRateLiquidation)};

    Number const rawCover = [&] {
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        // Compute minimum cover
        Number const minimumCover =
            tenthBipsOfValue(brokerSle->at(sfDebtTotal).value(), coverRateMinimum);

        // Apply coverRateLiquidation
        return std::min(tenthBipsOfValue(minimumCover, coverRateLiquidation), principalOutstanding);
    }();

    // rawCover is a product of multiplication and can carry more digits than STAmount's. Keep the
    // cap as an exact Number: rounding it to 16 digits first could drop digits that change
    // floor16(AssetsAvailable + cover).
    Number const cappedCover = std::min(rawCover, *brokerSle->at(sfCoverAvailable));

    if (Asset{vaultAsset}.integral())
    {
        // Fix the mode so the STAmount conversion truncates the fractional part.
        NumberRoundModeGuard const mg(Number::RoundingMode::TowardsZero);
        return STAmount{vaultAsset, cappedCover};
    }

    // Floor AssetsAvailable + cover at its posterior grid so the Vault side is exact, unless
    // AssetsAvailable has digits finer than the 16-digit cover can carry. The LoanBroker absorbs
    // the rounding: CoverAvailable - cover may need finer digits than its posterior grid and
    // rounds to nearest, as the broker's trust line does. Downward also keeps the 19-digit
    // AssetsAvailable + cover sum from rounding up past cappedCover.
    NumberRoundModeGuard const mg(Number::RoundingMode::Downward);
    return creditToPosteriorAvailableScale(vaultSle, cappedCover, Number::RoundingMode::Downward);
}

namespace {

// Defaults a Loan on a FixedPrecision Vault. Cover is the raw XLS-66
// First-Loss Capital amount, capped at the LoanBroker's CoverAvailable and
// floored so AssetsAvailable + cover lands exactly on its posterior grid (a
// no-op for integral assets). AssetsAvailable rises by cover through the cash writer;
// AssetsDeployed drops by the Loan's full PrincipalOutstanding exactly, and
// AssetsTotal is re-derived from AssetsAvailable + AssetsDeployed by the
// writer's sync -- this function never touches sfAssetsTotal directly.
[[nodiscard]] TER
defaultLoanFixedPrecision(
    ApplyView& view,
    SLE::Ref loanSle,
    SLE::Ref brokerSle,
    SLE::Ref vaultSle,
    beast::Journal j)
{
    Number const principalOutstanding = loanSle->at(sfPrincipalOutstanding);
    Number const scheduledInterest = loanSle->at(sfTotalValueOutstanding) - principalOutstanding -
        loanSle->at(sfManagementFeeOutstanding);

    STAmount const coverAmount = LoanManage::calculateDefaultCover(loanSle, brokerSle, vaultSle);

    // The broker's CoverAvailable decrease and the broker-to-vault transfer
    // both use this amount. AssetsAvailable + cover is exact unless
    // AssetsAvailable has digits finer than the 16-digit cover can carry; then
    // adjustVaultBalances rounds the sum. CoverAvailable - cover may need finer
    // digits than the broker's posterior grid; it rounds to nearest, as the
    // broker's trust line does.

    Number const loss = loanSle->isFlag(lsfLoanImpaired) ? -principalOutstanding : 0;
    if (auto const ter = adjustVaultBalances(
            vaultSle,
            {
                .cash = coverAmount,
                .deployed = -principalOutstanding,
                .yield = -scheduledInterest,
                .loss = loss,
            },
            j);
        !isTesSuccess(ter))
        return ter;  // LCOV_EXCL_LINE
    view.update(vaultSle);

    brokerSle->at(sfDebtTotal) -= principalOutstanding;
    brokerSle->at(sfCoverAvailable) -= coverAmount;
    view.update(brokerSle);

    // A lease loan records what the vault and the cover lost, to recover
    // from its lease account.
    if (isLeaseLoan(*loanSle))
    {
        Number const cover = coverAmount;
        loanSle->at(sfLeaseClaimVault) = principalOutstanding - cover;
        loanSle->at(sfLeaseClaimCover) = cover;
    }

    loanSle->setFlag(lsfLoanDefault);
    loanSle->at(sfTotalValueOutstanding) = 0;
    loanSle->at(sfPaymentRemaining) = 0;
    loanSle->at(sfPrincipalOutstanding) = 0;
    loanSle->at(sfManagementFeeOutstanding) = 0;
    loanSle->at(sfNextPaymentDueDate) = 0;
    view.update(loanSle);

    if (coverAmount == beast::kZero)
        return tesSUCCESS;

    return accountSend(
        view,
        brokerSle->at(sfAccount),
        vaultSle->at(sfAccount),
        coverAmount,
        j,
        {},
        WaiveTransferFee::Yes);
}

}  // namespace

TER
LoanManage::defaultLoan(
    ApplyView& view,
    SLE::Ref loanSle,
    SLE::Ref brokerSle,
    SLE::Ref vaultSle,
    beast::Journal j)
{
    if (getVaultVersion(vaultSle) == VaultVersion::FixedPrecision)
        return defaultLoanFixedPrecision(view, loanSle, brokerSle, vaultSle, j);

    auto const vaultAsset = *vaultSle->at(sfAsset);

    // Settle this loan, then stop it accruing if impairment has not already.
    bool const continuousAccrual = view.rules().enabled(featureVaultContinuousAccrual) &&
        getAccountingMethod(vaultSle) == kVaultAccountingAccrual;
    if (continuousAccrual && !loanSle->isFlag(lsfLoanImpaired))
    {
        accrueLoan(view, loanSle, brokerSle, vaultSle);
        adjustAccrualRate(view, vaultSle, -loanAccrualRate(loanSle, brokerSle));
    }

    // Calculate the amount of the Default that First-Loss Capital covers:

    std::int32_t const loanScale = loanSle->at(sfLoanScale);
    auto brokerDebtTotalProxy = brokerSle->at(sfDebtTotal);

    Number const totalDefaultAmount = loanVaultExposure(vaultSle, loanSle);

    // The loan's scheduled interest the clock has not recognized will never be
    // earned, so it leaves the budget.
    if (continuousAccrual)
    {
        Number const unrecognized =
            loanInterestOutstanding(loanSle) - loanSle->at(sfAccruedInterest);
        auto unearnedProxy = vaultSle->at(sfUnearnedInterest);
        if (unrecognized > Number{})
        {
            unearnedProxy =
                *unearnedProxy > unrecognized ? *unearnedProxy - unrecognized : Number{};
        }
    }

    // Apply the First-Loss Capital to the Default Amount
    TenthBips32 const coverRateMinimum{brokerSle->at(sfCoverRateMinimum)};
    TenthBips32 const coverRateLiquidation{brokerSle->at(sfCoverRateLiquidation)};
    auto const defaultCovered = [&] {
        // Always round the minimum required up.
        NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
        auto const minimumCover = tenthBipsOfValue(brokerDebtTotalProxy.value(), coverRateMinimum);
        // Round the liquidation amount up, too
        auto const covered = roundToAsset(
            vaultAsset,
            /*
             * This formula is from the XLS-66 spec, section 3.2.3.2 (State
             * Changes), specifically "if the `tfLoanDefault` flag is set" /
             * "Apply the First-Loss Capital to the Default Amount"
             */
            std::min(tenthBipsOfValue(minimumCover, coverRateLiquidation), totalDefaultAmount),
            loanScale);
        auto const coverAvailable = *brokerSle->at(sfCoverAvailable);

        return std::min(covered, coverAvailable);
    }();

    auto const vaultDefaultAmount = totalDefaultAmount - defaultCovered;

    // Update the Vault object:

    // The vault may be at a different scale than the loan. Reduce rounding
    // errors during the accounting by rounding some of the values to that
    // scale.
    auto const vaultScale = getVaultScale(vaultSle);

    {
        // Decrease the Total Value of the Vault:
        auto vaultTotalProxy = vaultSle->at(sfAssetsTotal);
        auto vaultAvailableProxy = vaultSle->at(sfAssetsAvailable);

        if (vaultTotalProxy < vaultDefaultAmount)
        {
            // LCOV_EXCL_START
            JLOG(j.warn()) << "Vault total assets is less than the vault default amount";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }

        auto const vaultDefaultRounded = roundToAsset(
            vaultAsset, vaultDefaultAmount, vaultScale, Number::RoundingMode::Downward);
        vaultTotalProxy -= vaultDefaultRounded;
        // Increase the Asset Available of the Vault by liquidated First-Loss
        // Capital and any unclaimed funds amount:
        vaultAvailableProxy += defaultCovered;
        if (*vaultAvailableProxy > *vaultTotalProxy && !vaultAsset.integral())
        {
            auto const difference = vaultAvailableProxy - vaultTotalProxy;
            JLOG(j.debug()) << "Vault assets available: " << *vaultAvailableProxy << "("
                            << vaultAvailableProxy.value().exponent()
                            << "), Total: " << *vaultTotalProxy << "("
                            << vaultTotalProxy.value().exponent() << "), Difference: " << difference
                            << "(" << difference.exponent() << ")";
            if (vaultAvailableProxy.value().exponent() - difference.exponent() > 13)
            {
                // If the difference is dust, bring the total up to match
                // the available
                JLOG(j.debug()) << "Difference between vault assets available and total is "
                                   "dust. Set both to the larger value.";
                vaultTotalProxy = vaultAvailableProxy;
            }
        }
        if (*vaultAvailableProxy > *vaultTotalProxy)
        {
            // LCOV_EXCL_START
            JLOG(j.fatal()) << "Vault assets available must not be greater "
                               "than assets outstanding. Available: "
                            << *vaultAvailableProxy << ", Total: " << *vaultTotalProxy;
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }

        // The loss has been realized
        if (loanSle->isFlag(lsfLoanImpaired))
        {
            auto const vaultLossUnrealizedProxy = vaultSle->at(sfLossUnrealized);
            if (vaultLossUnrealizedProxy < totalDefaultAmount)
            {
                // LCOV_EXCL_START
                JLOG(j.warn()) << "Vault unrealized loss is less than the default amount";
                return tefBAD_LEDGER;
                // LCOV_EXCL_STOP
            }
            adjustImpreciseNumber(
                vaultLossUnrealizedProxy, -totalDefaultAmount, vaultAsset, vaultScale);
        }
        view.update(vaultSle);
    }

    // Update the LoanBroker object:

    {
        // Decrease the Debt of the LoanBroker:
        adjustImpreciseNumber(brokerDebtTotalProxy, -totalDefaultAmount, vaultAsset, vaultScale);
        // Decrease the First-Loss Capital Cover Available:
        auto coverAvailableProxy = brokerSle->at(sfCoverAvailable);
        if (coverAvailableProxy < defaultCovered)
        {
            // LCOV_EXCL_START
            JLOG(j.warn()) << "LoanBroker cover available is less than amount covered";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
        coverAvailableProxy -= defaultCovered;
        view.update(brokerSle);
    }

    // Update the Loan object:
    loanSle->setFlag(lsfLoanDefault);

    // A lease loan records what the vault and the cover lost, to recover
    // from its lease account.
    if (isLeaseLoan(*loanSle))
    {
        loanSle->at(sfLeaseClaimVault) = vaultDefaultAmount;
        loanSle->at(sfLeaseClaimCover) = defaultCovered;
    }

    loanSle->at(sfTotalValueOutstanding) = 0;
    loanSle->at(sfPaymentRemaining) = 0;
    loanSle->at(sfPrincipalOutstanding) = 0;
    loanSle->at(sfManagementFeeOutstanding) = 0;
    loanSle->at(sfAccruedInterest) = Number{};
    // Zero out the next due date. Since it's default, it'll be removed from
    // the object.
    loanSle->at(sfNextPaymentDueDate) = 0;
    view.update(loanSle);

    // Return funds from the LoanBroker pseudo-account to the
    // Vault pseudo-account:
    return accountSend(
        view,
        brokerSle->at(sfAccount),
        vaultSle->at(sfAccount),
        STAmount{vaultAsset, defaultCovered},
        j,
        {},
        WaiveTransferFee::Yes);
}

TER
LoanManage::impairLoan(
    ApplyView& view,
    SLE::Ref loanSle,
    SLE::ConstRef brokerSle,
    SLE::Ref vaultSle,
    Asset const& vaultAsset,
    beast::Journal j)
{
    bool const fixEnabled340 = view.rules().enabled(fixCleanup3_4_0);

    if (fixEnabled340 && !isPaymentLate(view, loanSle))
    {
        JLOG(j.warn()) << "Cannot impair a loan that is not late";
        return tecTOO_SOON;
    }

    // Settle this loan before the loss is measured, so the interest its clock
    // recognized is in AssetsTotal and in its sfAccruedInterest and the paper
    // loss covers it; then stop it accruing. Continuing to accrue on a loan
    // that may never pay is the Legacy defect in miniature.
    if (view.rules().enabled(featureVaultContinuousAccrual) &&
        getAccountingMethod(vaultSle) == kVaultAccountingAccrual)
    {
        accrueLoan(view, loanSle, brokerSle, vaultSle);
        adjustAccrualRate(view, vaultSle, -loanAccrualRate(loanSle, brokerSle));
    }

    bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
    Number const lossUnrealized = loanVaultExposure(vaultSle, loanSle);

    // Update the Vault object (set "paper loss")
    if (fixedPrecision)
    {
        // adjustVaultBalances's own LU' > AD' check covers the comparison
        // against AssetsDeployed.
        if (auto const ter = adjustVaultBalances(vaultSle, {.loss = lossUnrealized}, j);
            !isTesSuccess(ter))
        {
            // LCOV_EXCL_START
            JLOG(j.warn()) << "Vault unrealized loss is too large, and will corrupt the vault.";
            return ter;
            // LCOV_EXCL_STOP
        }
    }
    else
    {
        auto const vaultLossUnrealizedProxy = vaultSle->at(sfLossUnrealized);
        // The vault may be at a different scale than the loan. Reduce rounding
        // errors during the accounting by rounding some of the values to that
        // scale.
        auto const vaultScale = getVaultScale(vaultSle);
        adjustImpreciseNumber(vaultLossUnrealizedProxy, lossUnrealized, vaultAsset, vaultScale);
        if (vaultLossUnrealizedProxy >
            vaultSle->at(sfAssetsTotal) - vaultSle->at(sfAssetsAvailable))
        {
            // Having a loss greater than the vault's unavailable assets
            // will leave the vault in an invalid / inconsistent state.
            JLOG(j.warn()) << "Vault unrealized loss is too large, and will corrupt the vault.";
            return tecLIMIT_EXCEEDED;  // LCOV_EXCL_LINE
        }
    }

    view.update(vaultSle);

    // Update the Loan object
    loanSle->setFlag(lsfLoanImpaired);

    if (!fixEnabled340)
    {
        auto loanNextDueProxy = loanSle->at(sfNextPaymentDueDate);
        if (!isPaymentLate(view, loanSle))
        {
            // loan payment is not yet late move the next payment due date to now
            loanNextDueProxy = view.parentCloseTime().time_since_epoch().count();
        }
    }
    view.update(loanSle);

    return tesSUCCESS;
}

[[nodiscard]] TER
LoanManage::unimpairLoan(
    ApplyView& view,
    SLE::Ref loanSle,
    SLE::ConstRef brokerSle,
    SLE::Ref vaultSle,
    Asset const& vaultAsset,
    beast::Journal j)
{
    // Update the Vault object (clear "paper loss")
    bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
    Number const lossReversed = loanVaultExposure(vaultSle, loanSle);
    if (fixedPrecision)
    {
        // adjustVaultBalances's own LU' < 0 check covers the comparison.
        if (auto const ter = adjustVaultBalances(vaultSle, {.loss = -lossReversed}, j);
            !isTesSuccess(ter))
            return ter;  // LCOV_EXCL_LINE
    }
    else
    {
        auto const vaultLossUnrealizedProxy = vaultSle->at(sfLossUnrealized);
        if (vaultLossUnrealizedProxy < lossReversed)
        {
            // LCOV_EXCL_START
            JLOG(j.warn()) << "Vault unrealized loss is less than the amount to be cleared";
            return tefBAD_LEDGER;
            // LCOV_EXCL_STOP
        }
        // The vault may be at a different scale than the loan. Reduce rounding
        // errors during the accounting by rounding some of the values to that
        // scale.
        auto const vaultScale = getVaultScale(vaultSle);
        adjustImpreciseNumber(vaultLossUnrealizedProxy, -lossReversed, vaultAsset, vaultScale);
    }

    // The impaired interval earns nothing: restart this loan's clock now and
    // take its rate back on.
    if (view.rules().enabled(featureVaultContinuousAccrual) &&
        getAccountingMethod(vaultSle) == kVaultAccountingAccrual)
    {
        loanSle->at(sfLastAccrualTime) = view.parentCloseTime().time_since_epoch().count();
        adjustAccrualRate(view, vaultSle, loanAccrualRate(loanSle, brokerSle));
    }

    view.update(vaultSle);

    // Update the Loan object
    loanSle->clearFlag(lsfLoanImpaired);
    if (!view.rules().enabled(fixCleanup3_4_0))
    {
        auto const paymentInterval = loanSle->at(sfPaymentInterval);
        auto const normalPaymentDueDate =
            std::max(loanSle->at(sfPreviousPaymentDueDate), loanSle->at(sfStartDate)) +
            paymentInterval;

        if (!hasExpired(view, normalPaymentDueDate))
        {
            // loan was unimpaired within the payment interval
            loanSle->at(sfNextPaymentDueDate) = normalPaymentDueDate;
        }
        else
        {
            // loan was unimpaired after the original payment due date
            loanSle->at(sfNextPaymentDueDate) =
                view.parentCloseTime().time_since_epoch().count() + paymentInterval;
        }
    }
    view.update(loanSle);

    return tesSUCCESS;
}

TER
LoanManage::doApply()
{
    auto const& tx = ctx_.tx;
    auto& view = ctx_.view();

    auto const loanID = tx[sfLoanID];
    auto const loanSle = view.peek(keylet::loan(loanID));
    if (!loanSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const brokerID = loanSle->at(sfLoanBrokerID);
    auto const brokerSle = view.peek(keylet::loanBroker(brokerID));
    if (!brokerSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const vaultSle = view.peek(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const vaultAsset = vaultSle->at(sfAsset);

    auto const result = [&] -> TER {
        // Valid flag combinations are checked in preflight. No flags is valid -
        // just a noop.
        if (tx.isFlag(tfLoanDefault))
        {
            auto const ter = defaultLoan(view, loanSle, brokerSle, vaultSle, j_);
            // The free XRP of a lease loan pays the claims at once.
            if (!isTesSuccess(ter) || !isLeaseLoan(*loanSle))
                return ter;
            return leaseRecover(view, loanSle, brokerSle, vaultSle, j_);
        }
        if (tx.isFlag(tfLoanLeaseRecover))
            return leaseRecover(view, loanSle, brokerSle, vaultSle, j_);
        if (tx.isFlag(tfLoanImpair))
            return impairLoan(view, loanSle, brokerSle, vaultSle, vaultAsset, j_);
        if (tx.isFlag(tfLoanUnimpair))
            return unimpairLoan(view, loanSle, brokerSle, vaultSle, vaultAsset, j_);
        // NoOp, as described above.
        return tesSUCCESS;
    }();

    // A rolling vault's price struck earlier in this window no longer reflects a
    // vault whose value the impairment, its reversal or the default just moved.
    // The no-flag path moves no value, so it leaves the struck prices alone.
    if (isTesSuccess(result) && view.rules().enabled(featureVaultContinuousAccrual) &&
        (tx.isFlag(tfLoanDefault) || tx.isFlag(tfLoanImpair) || tx.isFlag(tfLoanUnimpair)))
        refreshStruckPrice(view, vaultSle);

    // Pre-amendment, associateAsset was only called on the noop (no flags)
    // path. Post-amendment, we call associateAsset on all successful paths.
    if (view.rules().enabled(fixCleanup3_1_3) && isTesSuccess(result))
    {
        bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
        [[maybe_unused]] bool const assetsEqualBeforeStore =
            fixedPrecision && vaultSle->at(sfAssetsAvailable) == vaultSle->at(sfAssetsTotal);

        associateAsset(*loanSle, vaultAsset);
        associateAsset(*brokerSle, vaultAsset);
        associateAsset(*vaultSle, vaultAsset);

        if (fixedPrecision)
        {
            [[maybe_unused]] Number const assetsAvailableAfter = *vaultSle->at(sfAssetsAvailable);
            [[maybe_unused]] Number const assetsTotalAfter = *vaultSle->at(sfAssetsTotal);
            XRPL_ASSERT_PARTS(
                assetsAvailableAfter <= assetsTotalAfter,
                "xrpl::LoanManage::doApply",
                "assets available must not be greater than assets outstanding");
            XRPL_ASSERT_PARTS(
                !assetsEqualBeforeStore || assetsAvailableAfter == assetsTotalAfter,
                "xrpl::LoanManage::doApply",
                "equal assets remain equal after storage");
        }
    }

    return result;
}

void
LoanManage::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanManage::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
