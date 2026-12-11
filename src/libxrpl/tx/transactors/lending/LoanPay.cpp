#include <xrpl/tx/transactors/lending/LoanPay.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/helpers/LeaseHelpers.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/Transactor.h>
#include <xrpl/tx/transactors/lending/LoanManage.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <optional>
#include <vector>

namespace xrpl {

namespace {
// Returns true if the transaction's payment amount is malformed. A loan
// payment must be strictly positive: zero would move nothing, and a negative
// amount is not a payment at all.
bool
isPaymentAmountInvalid(STAmount const& amount)
{
    return amount <= beast::kZero;
}

// Returns the balance stored on the ledger for a holder of `asset`: the raw
// XRP balance (not xrpLiquid, which subtracts the reserve), or the signed
// trust line or MPToken balance with no trust limit added. Not meaningful for
// the issuer, which holds no balance of its own.
STAmount
storedBalance(ReadView const& view, AccountID const& id, Asset const& asset, beast::Journal j)
{
    if (isXRP(asset))
    {
        auto const sle = view.read(keylet::account(id));
        if (!sle)
            return STAmount{asset};  // LCOV_EXCL_LINE
        return view.balanceHookIOU(id, xrpAccount(), sle->getFieldAmount(sfBalance));
    }
    return accountHolds(
        view,
        id,
        asset,
        FreezeHandling::IgnoreFreeze,
        AuthHandling::IgnoreAuth,
        j,
        SpendableHandling::SimpleBalance);
}

// Returns the account's balance in `asset`, for use only in fund-conservation
// checks. A holder's is its stored balance: a spendable balance would add the
// opposite trust limit, which can hide a small credit in rounding. An issuer
// has no stored balance, so its spendable balance is used instead.
STAmount
conservationBalance(ReadView const& view, AccountID const& id, Asset const& asset, beast::Journal j)
{
    if (id != asset.getIssuer())
        return storedBalance(view, id, asset, j);
    return accountHolds(
        view,
        id,
        asset,
        FreezeHandling::IgnoreFreeze,
        AuthHandling::IgnoreAuth,
        j,
        SpendableHandling::FullBalance);
}

/* A payment from a holder sends the Vault credit and the fee in one accountSendMulti. A set-off,
 * whose payer is the LoanBroker pseudo-account, pays both from the collateral through loanLineSend,
 * the fee to itself being only a credit to the cover. A fee into a pseudo-account line shared with
 * collateral goes through loanLineSend, and the cover rises by what it moved.
 */
TER
sendPaymentCredits(
    ApplyView& view,
    SLE::Ref brokerSle,
    AccountID const& payer,
    AccountID const& vaultPseudo,
    STAmount const& toVault,
    AccountID const& brokerPayee,
    Number const& toBroker,
    bool feeOnSharedLine,
    beast::Journal j)
{
    Asset const& asset = toVault.asset();
    AccountID const brokerPseudo = brokerSle->at(sfAccount);
    if (payer != brokerPseudo && !feeOnSharedLine)
    {
        return accountSendMulti(
            view,
            payer,
            asset,
            {{vaultPseudo, toVault}, {brokerPayee, toBroker}},
            j,
            WaiveTransferFee::Yes);
    }
    if (payer == brokerPseudo)
    {
        if (auto const paid = loanLineSend(view, brokerPseudo, vaultPseudo, toVault, false, j);
            !paid)
            return paid.error();
        if (brokerPayee == brokerPseudo || toBroker == beast::kZero)
            return tesSUCCESS;
        auto const fee =
            loanLineSend(view, brokerPseudo, brokerPayee, STAmount{asset, toBroker}, false, j);
        return fee ? TER{tesSUCCESS} : fee.error();
    }
    if (auto const ter =
            accountSend(view, payer, vaultPseudo, toVault, j, {}, WaiveTransferFee::Yes))
        return ter;
    auto const fee = loanLineSend(view, brokerPseudo, payer, STAmount{asset, toBroker}, true, j);
    if (!fee)
        return fee.error();
    loanAdjustCover(brokerSle, asset, *fee);
    return tesSUCCESS;
}

// tecPRECISION_LOSS when the pseudo-account's line cannot move by any part of amount.
TER
movesCollateral(
    ReadView const& view,
    SLE::ConstRef broker,
    STAmount const& amount,
    bool toLoan,
    beast::Journal j)
{
    if (loanLineMoveAmount(view, broker->at(sfAccount), amount, toLoan) > beast::kZero)
        return tesSUCCESS;
    JLOG(j.warn()) << "Collateral amount is below the last digit of the pseudo-account's line.";
    return tecPRECISION_LOSS;
}

/* Preclaim of tfLoanCollateralDeposit and tfLoanCollateralWithdraw by the
 * Borrower. Both need a LoanBroker with sfCollateralAsset, an amount in that
 * asset, a Loan that is not defaulted, and a loanLineMoveAmount above
 * zero. A deposit needs a Loan still being repaid and the Borrower's ability
 * to post the amount. A withdrawal needs at most sfCollateralAmount and the
 * pseudo-account's ability to return it; on a
 * Loan still being repaid it also needs a fresh price, no margin call that
 * LTV(priceHigh) above sfLTVMaintenance keeps open, and LTV(priceLow) after
 * the withdrawal at most sfLTVInitial.
 */
TER
preclaimCollateral(PreclaimContext const& ctx, SLE::ConstRef loan)
{
    auto const& tx = ctx.tx;
    auto const borrower = tx[sfAccount];
    auto const amount = tx[sfAmount];

    auto const broker = ctx.view.read(keylet::loanBroker(loan->at(sfLoanBrokerID)));
    if (!broker)               // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const collateralAsset = broker->at(~sfCollateralAsset);
    if (!collateralAsset)
    {
        JLOG(ctx.j.warn()) << "LoanBroker takes no collateral.";
        return tecNO_PERMISSION;
    }
    if (amount.asset() != *collateralAsset)
    {
        JLOG(ctx.j.warn()) << "Amount is not in the LoanBroker's CollateralAsset.";
        return tecWRONG_ASSET;
    }
    if (loan->isFlag(lsfLoanDefault))
    {
        JLOG(ctx.j.warn()) << "Loan is in default.";
        return tecNO_PERMISSION;
    }

    bool const repaid = loan->at(sfPaymentRemaining) == 0;
    auto const brokerPseudo = broker->at(sfAccount);
    if (tx.isFlag(tfLoanCollateralDeposit))
    {
        if (repaid)
        {
            JLOG(ctx.j.warn()) << "Loan is already paid off.";
            return tecNO_PERMISSION;
        }
        if (auto const ter = canPostCollateral(ctx.view, borrower, brokerPseudo, amount, ctx.j))
            return ter;
        return movesCollateral(ctx.view, broker, amount, true, ctx.j);
    }

    STAmount const held = loan->at(~sfCollateralAmount).value_or(STAmount{*collateralAsset});
    if (amount > held)
    {
        JLOG(ctx.j.warn()) << "Loan holds less collateral than the withdrawal.";
        return tecINSUFFICIENT_FUNDS;
    }
    if (auto const ter = canReturnCollateral(ctx.view, brokerPseudo, borrower, *collateralAsset))
        return ter;
    if (auto const ter = movesCollateral(ctx.view, broker, amount, false, ctx.j))
        return ter;
    if (repaid)
        return tesSUCCESS;

    auto const vault = ctx.view.read(keylet::vault(broker->at(sfVaultID)));
    if (!vault)                // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    Asset const vaultAsset = vault->at(sfAsset);
    auto const price = collateralPrice(ctx.view, broker, vaultAsset);
    if (!price)
        return price.error();
    Number const debt = loanCollateralDebt(ctx.view, loan, broker, vaultAsset);
    if (loan->isFieldPresent(sfMarginCallTime) &&
        loanLTVAbove(debt, held, price->high, TenthBips32{broker->at(sfLTVMaintenance)}))
    {
        JLOG(ctx.j.warn()) << "Loan has an open margin call.";
        return tecNO_PERMISSION;
    }
    if (loanLTVAbove(debt, held - amount, price->low, TenthBips32{broker->at(sfLTVInitial)}))
    {
        JLOG(ctx.j.warn()) << "Withdrawal leaves the loan above its initial loan-to-value.";
        return tecINSUFFICIENT_COLLATERAL;
    }
    return tesSUCCESS;
}

// The payment type of a LoanPay's flags; preflight allows at most one of them.
LoanPaymentType
paymentTypeOf(STTx const& tx)
{
    if (tx.isFlag(tfLoanLatePayment))
        return LoanPaymentType::Late;
    if (tx.isFlag(tfLoanFullPayment))
        return LoanPaymentType::Full;
    if (tx.isFlag(tfLoanOverpayment))
        return LoanPaymentType::Overpayment;
    return LoanPaymentType::Regular;
}

// Whether the collateral the pseudo-account's line sends for a seizure reaches the transaction's
// sfDeliverMin; true without one.
bool
seizesDeliverMin(
    ReadView const& view,
    SLE::ConstRef broker,
    STTx const& tx,
    STAmount const& seized,
    beast::Journal j)
{
    auto const deliverMin = tx[~sfDeliverMin];
    if (!deliverMin)
        return true;
    if (loanLineMoveAmount(view, broker->at(sfAccount), seized, false) < Number{*deliverMin})
    {
        JLOG(j.warn()) << "Liquidation seizes less collateral than DeliverMin.";
        return false;
    }
    return true;
}

// Sends seized collateral, when there is any, from the LoanBroker pseudo-account to the liquidator.
TER
seizeCollateral(
    ApplyView& view,
    SLE::Ref loan,
    SLE::ConstRef broker,
    AccountID const& liquidator,
    STAmount const& seized,
    beast::Journal j)
{
    if (seized <= beast::kZero)
        return tesSUCCESS;
    // Preclaim checked the pseudo-account can send the seized collateral to the liquidator.
    // LCOV_EXCL_START
    return loanCollateralTransfer(view, loan, broker, liquidator, seized, false, j);
    // LCOV_EXCL_STOP
}

/* Preclaim of tfLoanLiquidate, after the payer checks of a payment: the
 * liquidation terms (eligibility, a fresh price and a repayment), sfDeliverMin
 * in the collateral asset and at most the collateral seized, and the LoanBroker
 * pseudo-account's ability to send the collateral to the liquidator.
 */
TER
preclaimLiquidation(
    PreclaimContext const& ctx,
    SLE::ConstRef loan,
    SLE::ConstRef broker,
    Asset const& vaultAsset)
{
    auto const terms =
        loanLiquidationTerms(ctx.view, loan, broker, vaultAsset, ctx.tx[sfAmount], ctx.j);
    if (!terms)
        return terms.error();
    Asset const& collateralAsset = terms->seized.asset();
    if (auto const deliverMin = ctx.tx[~sfDeliverMin])
    {
        if (deliverMin->asset() != collateralAsset)
        {
            JLOG(ctx.j.warn()) << "DeliverMin is not in the LoanBroker's CollateralAsset.";
            return tecWRONG_ASSET;
        }
        if (!seizesDeliverMin(ctx.view, broker, ctx.tx, terms->seized, ctx.j))
            return tecPATH_PARTIAL;
    }
    return canReturnCollateral(ctx.view, broker->at(sfAccount), ctx.tx[sfAccount], collateralAsset);
}
}  // namespace

bool
LoanPay::checkExtraFeatures(PreflightContext const& ctx)
{
    if (!ctx.rules.enabled(featureLoanCollateral) && ctx.tx.isFieldPresent(sfDeliverMin))
        return false;
    return checkLendingProtocolDependencies(ctx.rules, ctx.tx);
}

std::uint32_t
LoanPay::getFlagsMask(PreflightContext const& ctx)
{
    if (ctx.rules.enabled(featureLoanCollateral))
        return tfLoanPayMask;
    // Without LoanCollateral the collateral flags are invalid.
    return tfLoanPayMask | tfLoanCollateralDeposit | tfLoanCollateralWithdraw | tfLoanLiquidate;
}

NotTEC
LoanPay::preflight(PreflightContext const& ctx)
{
    if (ctx.tx[sfLoanID] == beast::kZero)
        return temINVALID;

    if (isPaymentAmountInvalid(ctx.tx[sfAmount]))
        return temBAD_AMOUNT;

    // The loan payment flags are all mutually exclusive. If more than one is
    // set, the tx is malformed.
    static_assert(
        (tfLoanLatePayment | tfLoanFullPayment | tfLoanOverpayment | tfLoanCollateralDeposit |
         tfLoanCollateralWithdraw | tfLoanLiquidate) == ~(tfLoanPayMask | tfUniversal));
    auto const flagsSet = ctx.tx.getFlags() & ~(tfLoanPayMask | tfUniversal);
    if (std::popcount(flagsSet) > 1)
    {
        JLOG(ctx.j.warn()) << "Only one LoanPay flag can be set per tx. " << flagsSet
                           << " is too many.";
        return temINVALID_FLAG;
    }

    if (ctx.tx.isFieldPresent(sfDeliverMin) && !ctx.tx.isFlag(tfLoanLiquidate))
    {
        JLOG(ctx.j.warn()) << "DeliverMin is only allowed with tfLoanLiquidate.";
        return temMALFORMED;
    }
    if (auto const deliverMin = ctx.tx[~sfDeliverMin]; deliverMin && *deliverMin <= beast::kZero)
    {
        JLOG(ctx.j.warn()) << "DeliverMin is not positive.";
        return temBAD_AMOUNT;
    }

    return tesSUCCESS;
}

XRPAmount
LoanPay::calculateBaseFee(ReadView const& view, STTx const& tx)
{
    auto const fixEnabled313 = view.rules().enabled(fixCleanup3_1_3);
    auto const fixEnabled340 = view.rules().enabled(fixCleanup3_4_0);

    using namespace lending;

    auto const normalCost = Transactor::calculateBaseFee(view, tx);

    if (fixEnabled340 && isPaymentAmountInvalid(tx.getFieldAmount(sfAmount)))
    {
        // Let preflight worry about the error for this
        return normalCost;
    }

    if (tx.isFlag(tfLoanFullPayment) || tx.isFlag(tfLoanLatePayment) ||
        tx.isFlag(tfLoanCollateralDeposit) || tx.isFlag(tfLoanCollateralWithdraw))
    {
        // One full or late payment, or one collateral move, is one set of calculations.
        return normalCost;
    }

    // The fee is based on the potential number of payments, unless the loan is
    // being fully paid off.
    auto const amount = tx[sfAmount];
    auto const loanID = tx[sfLoanID];

    auto const loanSle = view.read(keylet::loan(loanID));
    if (!loanSle)
    {
        // Let preclaim worry about the error for this
        return normalCost;
    }

    if (loanSle->at(sfPaymentRemaining) <= kLoanPaymentsPerFeeIncrement)
    {
        // If there are fewer than kLoanPaymentsPerFeeIncrement payments left to
        // pay, we can skip the computations.
        return normalCost;
    }

    if (isPaymentLate(view, loanSle))
    {
        // If the payment is late, and the late payment flag is not set, it'll
        // fail. Uses isPaymentLate() so the fee matches apply at the exact
        // NextPaymentDueDate boundary (Exclusive once fixCleanup3_4_0 is
        // enabled): a catch-up at that instant can still process up to
        // kLoanMaximumPaymentsPerTransaction payments.
        return normalCost;
    }

    // LCOV_EXCL_START
    auto const brokerSle = view.read(keylet::loanBroker(loanSle->at(sfLoanBrokerID)));
    if (!brokerSle)
    {
        // Let preclaim worry about the error for this
        return normalCost;
    }
    auto const vaultSle = view.read(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)
    {
        // Let preclaim worry about the error for this
        return normalCost;
    }
    // LCOV_EXCL_STOP

    auto const asset = vaultSle->at(sfAsset);

    if (asset != amount.asset())
    {
        // Let preclaim worry about the error for this
        return normalCost;
    }

    auto const scale = loanSle->at(sfLoanScale);

    auto const regularPayment = roundPeriodicPayment(asset, loanSle->at(sfPeriodicPayment), scale) +
        loanSle->at(sfLoanServiceFee);

    // If making an overpayment, count it as a full payment because it will do
    // about the same amount of work, if not more.
    NumberRoundModeGuard const mg(
        tx.isFlag(tfLoanOverpayment) ? Number::RoundingMode::Upward
                                     : Number::RoundingMode::Downward);

    static_assert(kLoanMaximumPaymentsPerTransaction % kLoanPaymentsPerFeeIncrement == 0);
    static constexpr std::int64_t kMaxFeeIncrements =
        kLoanMaximumPaymentsPerTransaction / kLoanPaymentsPerFeeIncrement;

    if (fixEnabled313 && amount >= regularPayment * kLoanMaximumPaymentsPerTransaction)
    {
        // The payment handler will never process more than
        // loanMaximumPaymentsPerTransaction payments (including overpayments),
        // and one fee increment is charged for every
        // loanPaymentsPerFeeIncrement, so don't charge more than
        // loanMaximumPaymentsPerTransaction / loanPaymentsPerFeeIncrement fee
        // increments.
        return kMaxFeeIncrements * normalCost;
    }

    // Estimate how many payments will be made
    Number const numPaymentEstimate = static_cast<std::int64_t>(amount / regularPayment);

    // Charge one base fee per paymentsPerFeeIncrement payments, rounding up.
    // This set round is safe because there's a mode guard just above
    Number::setround(Number::RoundingMode::Upward);
    auto const feeIncrements = std::max(
        std::int64_t(1),
        static_cast<std::int64_t>(numPaymentEstimate / kLoanPaymentsPerFeeIncrement));
    XRPL_ASSERT(
        !view.rules().enabled(fixCleanup3_1_3) || feeIncrements <= kMaxFeeIncrements,
        "xrpl::LoanPay::calculateBaseFee : number of fee increments is in "
        "range");

    return feeIncrements * normalCost;
}

TER
LoanPay::preclaim(PreclaimContext const& ctx)
{
    auto const& tx = ctx.tx;

    auto const account = tx[sfAccount];
    auto const loanID = tx[sfLoanID];
    auto const amount = tx[sfAmount];

    auto const loanSle = ctx.view.read(keylet::loan(loanID));
    if (!loanSle)
    {
        JLOG(ctx.j.warn()) << "Loan does not exist.";
        return tecNO_ENTRY;
    }

    if (loanSle->at(sfBorrower) != account && !tx.isFlag(tfLoanLiquidate))
    {
        JLOG(ctx.j.warn()) << "Loan does not belong to the account.";
        return tecNO_PERMISSION;
    }

    if (tx.isFlag(tfLoanCollateralDeposit) || tx.isFlag(tfLoanCollateralWithdraw))
        return preclaimCollateral(ctx, loanSle);

    if (tx.isFlag(tfLoanOverpayment) && !loanSle->isFlag(lsfLoanOverpayment))
    {
        JLOG(ctx.j.warn()) << "Requested overpayment on a loan that doesn't allow it";
        return ctx.view.rules().enabled(fixCleanup3_1_3) ? TER{tecNO_PERMISSION} : temINVALID_FLAG;
    }

    auto const principalOutstanding = loanSle->at(sfPrincipalOutstanding);
    auto const paymentRemaining = loanSle->at(sfPaymentRemaining);

    if (paymentRemaining == 0 || principalOutstanding == 0)
    {
        // A recovery of a defaulted Loan's claims pays a Loan with nothing outstanding.
        bool const recovery = tx.isFlag(tfLoanLiquidate) && loanSle->isFlag(lsfLoanDefault) &&
            loanRecoveryClaims(loanSle) > beast::kZero;
        if (!recovery)
        {
            JLOG(ctx.j.warn()) << "Loan is already paid off.";
            return tecKILLED;
        }
    }

    auto const loanBrokerID = loanSle->at(sfLoanBrokerID);
    auto const loanBrokerSle = ctx.view.read(keylet::loanBroker(loanBrokerID));
    if (!loanBrokerSle)  // LCOV_EXCL_LINE
    {
        // This should be impossible
        // LCOV_EXCL_START
        JLOG(ctx.j.fatal()) << "LoanBroker does not exist.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }
    auto const vaultID = loanBrokerSle->at(sfVaultID);
    auto const vaultSle = ctx.view.read(keylet::vault(vaultID));
    if (!vaultSle)  // LCOV_EXCL_LINE
    {
        // This should be impossible
        // LCOV_EXCL_START
        JLOG(ctx.j.fatal()) << "Vault does not exist.";
        return tefBAD_LEDGER;
        // LCOV_EXCL_STOP
    }
    auto const asset = vaultSle->at(sfAsset);
    auto const vaultPseudoAccount = vaultSle->at(sfAccount);

    if (amount.asset() != asset)
    {
        JLOG(ctx.j.warn()) << "Loan amount does not match the Vault asset.";
        return tecWRONG_ASSET;
    }

    if (auto const ret = checkFrozen(ctx.view, account, asset))
    {
        JLOG(ctx.j.warn()) << "Borrower account is frozen.";
        return ret;
    }
    if (auto const ret = checkDeepFrozen(ctx.view, vaultPseudoAccount, asset))
    {
        JLOG(ctx.j.warn()) << "Vault pseudo-account can not receive funds (deep frozen).";
        return ret;
    }
    if (auto const ret = requireAuth(ctx.view, asset, account))
    {
        JLOG(ctx.j.warn()) << "Borrower account is not authorized.";
        return ret;
    }
    // Make sure the borrower has enough funds to make the payment!
    // Do not support "partial payments" - if the transaction says to pay X,
    // then the account must have X available, even if the loan payment takes
    // less.
    if (auto const balance = accountHolds(
            ctx.view,
            account,
            asset,
            FreezeHandling::ZeroIfFrozen,
            AuthHandling::ZeroIfUnauthorized,
            ctx.j,
            SpendableHandling::FullBalance);
        balance < amount)
    {
        JLOG(ctx.j.warn()) << "Payment amount too large. Amount: " << to_string(amount.getJson())
                           << ". Balance: " << to_string(balance.getJson());
        return tecINSUFFICIENT_FUNDS;
    }

    if (tx.isFlag(tfLoanLiquidate))
        return preclaimLiquidation(ctx, loanSle, loanBrokerSle, asset);

    return tesSUCCESS;
}

namespace {

// The payment that pays off a lease loan sends the lease account's free XRP,
// all but the units of its leased accounts, to the borrower.
[[nodiscard]] TER
payLeaseOnPayoff(ApplyView& view, SLE::Ref loanSle, beast::Journal j)
{
    if (!isLeaseLoan(*loanSle) || !isLoanPaidOff(*loanSle))
        return tesSUCCESS;
    return leasePayFreeToBorrower(view, loanSle, j);
}

}  // namespace

/* The fee goes to the broker owner when the LoanBroker holds at least its
 * minimum cover and the owner can receive the asset, and otherwise into cover
 * on the pseudo-account, which then must not be deep frozen. The Loan is
 * unimpaired before the payment is computed so the reversal uses its values
 * before the payment.
 */
std::expected<LoanPay::PaymentSetup, TER>
LoanPay::preparePayment(
    ApplyView& view,
    SLE::Ref loanSle,
    SLE::Ref brokerSle,
    SLE::Ref vaultSle,
    beast::Journal j)
{
    std::int32_t const loanScale = loanSle->at(sfLoanScale);
    auto const brokerOwner = brokerSle->at(sfOwner);
    auto const brokerPseudoAccount = brokerSle->at(sfAccount);
    auto const asset = *vaultSle->at(sfAsset);
    // Determine where to send the broker's fee
    TenthBips32 const coverRateMinimum{brokerSle->at(sfCoverRateMinimum)};
    auto debtTotalProxy = brokerSle->at(sfDebtTotal);

    bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
    auto const vaultScale = getVaultScale(vaultSle);

    // Send the broker fee to the owner if they have sufficient cover available,
    // _and_ if the owner can receive funds
    // _and_ if the broker is authorized to hold funds. If not, so as not to
    // block the payment, add it to the cover balance (send it to the broker
    // pseudo account).
    //
    // Normally freeze status is checked in preclaim, but we do it here to
    // avoid duplicating the check. It'll claim a fee either way.
    bool const sendBrokerFeeToOwner = [&] {
        // In the fixCleanup3_2_0 path, vault-related values (for example,
        // DebtTotal) use vaultScale. The legacy path below intentionally retains
        // its pre-amendment loanScale behavior.
        auto const minCover = [&] {
            if (view.rules().enabled(fixCleanup3_2_0))
            {
                return minimumBrokerCover(debtTotalProxy.value(), coverRateMinimum, vaultSle);
            }
            // Round the minimum required cover up to be conservative. This ensures
            // CoverAvailable never drops below the theoretical minimum, protecting
            // the broker's solvency.
            NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
            return roundToAsset(
                asset, tenthBipsOfValue(debtTotalProxy.value(), coverRateMinimum), loanScale);
        }();
        return brokerSle->at(sfCoverAvailable) >= minCover &&
            !isDeepFrozen(view, brokerOwner, asset) &&
            !requireAuth(view, asset, brokerOwner, AuthType::StrongAuth);
    }();

    auto const brokerPayee = sendBrokerFeeToOwner ? brokerOwner : brokerPseudoAccount;
    if (!sendBrokerFeeToOwner)
    {
        // If we can't send the fee to the owner, and the pseudo-account is
        // frozen, then we have to fail the payment.
        if (auto const ret = checkDeepFrozen(view, brokerPayee, asset))
        {
            JLOG(j.warn()) << "Both Loan Broker and Loan Broker pseudo-account "
                              "can not receive funds (deep frozen).";
            return std::unexpected(ret);
        }
    }

    //------------------------------------------------------
    // Loan object state changes

    // Unimpair the loan if it was impaired. Do this before the payment is
    // attempted, so the original values can be used. If the payment fails, this
    // change will be discarded.
    if (loanSle->isFlag(lsfLoanImpaired))
    {
        // unimpairLoan fails only on the tefBAD_LEDGER states it guards against.
        // LCOV_EXCL_START
        if (auto const ret =
                LoanManage::unimpairLoan(view, loanSle, brokerSle, vaultSle, asset, j))
        {
            JLOG(j.fatal()) << "Failed to unimpair loan before payment.";
            return std::unexpected(ret);
        }
        // LCOV_EXCL_STOP
    }

    auto const scheduledInterest = [&loanSle] {
        return loanSle->at(sfTotalValueOutstanding) - loanSle->at(sfPrincipalOutstanding) -
            loanSle->at(sfManagementFeeOutstanding);
    };
    Number const scheduledInterestBefore = fixedPrecision ? scheduledInterest() : kNumZero;

    // An accrual vault has recognized this loan's interest by its clock up to
    // now. Settle the loan before the payment moves it on.
    bool const accrualVault = view.rules().enabled(featureVaultContinuousAccrual) &&
        getAccountingMethod(vaultSle) == kVaultAccountingAccrual;
    Number rateBefore{};
    Number interestOutstandingBefore{};
    if (accrualVault)
    {
        accrueLoan(view, loanSle, brokerSle, vaultSle);
        rateBefore = loanAccrualRate(loanSle, brokerSle);
        interestOutstandingBefore = loanInterestOutstanding(loanSle);
    }

    return PaymentSetup{
        .brokerPayee = brokerPayee,
        .sendBrokerFeeToOwner = sendBrokerFeeToOwner,
        .scheduledInterestBefore = scheduledInterestBefore,
        .vaultScale = vaultScale,
        .accrualVault = accrualVault,
        .rateBefore = rateBefore,
        .interestOutstandingBefore = interestOutstandingBefore,
    };
}

/* The Vault credit is the principal and interest paid rounded down at the
 * posterior AssetsAvailable grid on a FixedPrecision Vault and at the Vault
 * scale otherwise, then for a set-off at the last digit of the LoanBroker
 * pseudo-account's holding. A fee redirected into cover on a FixedPrecision
 * Vault is rounded down at the posterior CoverAvailable grid; any other fee is the
 * exact feePaid. Each rounds the exact Number sum, since rounding it to 16
 * digits first could drop a tail that moves the floor of balance + sum.
 */
LoanPay::PaymentCredits
LoanPay::paymentCredits(
    PaymentSetup const& setup,
    SLE::ConstRef vaultSle,
    SLE::ConstRef brokerSle,
    LoanPaymentParts const& parts)
{
    Asset const asset = vaultSle->at(sfAsset);
    bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
    auto const totalPaidToVaultRaw = parts.principalPaid + parts.interestPaid;
    // gcc counts cleanup branches for the conditional STAmount temporaries; they have no source
    // condition.
    // LCOV_EXCL_START
    STAmount toVault = fixedPrecision
        ? creditToPosteriorAvailableScale(
              vaultSle, totalPaidToVaultRaw, Number::RoundingMode::Downward)
        : STAmount{
              asset,
              roundToAsset(
                  asset, totalPaidToVaultRaw, setup.vaultScale, Number::RoundingMode::Downward)};
    // LCOV_EXCL_STOP
    XRPL_ASSERT_PARTS(
        !asset.integral() || totalPaidToVaultRaw == Number(toVault),
        "xrpl::LoanPay::paymentCredits",
        "rounding does nothing for integral asset");
    // A set-off pays the credit from the LoanBroker pseudo-account, which sends at its last digit.
    if (setup.payerExponent && !asset.integral())
        toVault = roundToScale(toVault, *setup.payerExponent, Number::RoundingMode::Downward);
    // gcc counts a cleanup branch for the conditional STAmount temporary; it has no source
    // condition.
    // LCOV_EXCL_START
    Number const toBroker = fixedPrecision && !setup.sendBrokerFeeToOwner
        ? Number(creditToPosteriorBrokerCoverScale(
              vaultSle, brokerSle, parts.feePaid, Number::RoundingMode::Downward))
        : parts.feePaid;
    // LCOV_EXCL_STOP
    // gcc counts a cleanup branch for the STAmount member; it has no source condition.
    // LCOV_EXCL_START
    return PaymentCredits{.toVault = toVault, .toBroker = toBroker};
    // LCOV_EXCL_STOP
}

/* Runs after the payment's parts are applied to the Loan: clears a cured
 * margin call, moves the LoanBroker's sfDebtTotal and the Vault's balances by
 * the parts and the credits, sends the credits from payer, and checks that
 * the payer, Vault pseudo-account and fee payee balances are conserved.
 */
TER
LoanPay::settlePayment(
    ApplyViewContext ctx,
    PaymentSetup const& setup,
    PaymentCredits const& credits,
    AccountID const& payer,
    STAmount const& amount,
    SLE::Ref loanSle,
    SLE::Ref brokerSle,
    SLE::Ref vaultSle,
    LoanPaymentParts const& parts,
    beast::Journal j)
{
    ApplyView& view = ctx.view;
    std::int32_t const loanScale = loanSle->at(sfLoanScale);
    auto const vaultPseudoAccount = vaultSle->at(sfAccount);
    auto const asset = *vaultSle->at(sfAsset);
    bool const fixedPrecision = getVaultVersion(vaultSle) == VaultVersion::FixedPrecision;
    auto const vaultScale = setup.vaultScale;
    auto const& brokerPayee = setup.brokerPayee;
    bool const sendBrokerFeeToOwner = setup.sendBrokerFeeToOwner;
    auto const brokerPayeeSle = view.peek(keylet::account(brokerPayee));
    Number const scheduledInterestBefore = setup.scheduledInterestBefore;
    auto const scheduledInterest = [&loanSle] {
        return loanSle->at(sfTotalValueOutstanding) - loanSle->at(sfPrincipalOutstanding) -
            loanSle->at(sfManagementFeeOutstanding);
    };
    bool const accrualVault = setup.accrualVault;
    Number const rateBefore = setup.rateBefore;
    Number const interestOutstandingBefore = setup.interestOutstandingBefore;

    // If the payment computation completed without error, the loanSle object has been modified.
    clearMarginCallIfCured(view, loanSle, brokerSle, asset);
    view.update(loanSle);

    Number const scheduledInterestDelta =
        fixedPrecision ? scheduledInterest() - scheduledInterestBefore : kNumZero;

    XRPL_ASSERT_PARTS(
        // It is possible to pay 0 principal
        parts.principalPaid >= 0,
        "xrpl::LoanPay::settlePayment",
        "valid principal paid");
    XRPL_ASSERT_PARTS(
        // It is possible to pay 0 interest
        parts.interestPaid >= 0,
        "xrpl::LoanPay::settlePayment",
        "valid interest paid");
    XRPL_ASSERT_PARTS(
        // It should not be possible to pay 0 total
        parts.principalPaid + parts.interestPaid > 0,
        "xrpl::LoanPay::settlePayment",
        "valid total paid");
    XRPL_ASSERT_PARTS(parts.feePaid >= 0, "xrpl::LoanPay::settlePayment", "valid fee paid");

    if (parts.principalPaid < 0 || parts.interestPaid < 0 || parts.feePaid < 0)  // LCOV_EXCL_LINE
    {
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "Loan payment computation returned invalid values.";
        return tecLIMIT_EXCEEDED;
        // LCOV_EXCL_STOP
    }

    // The interest this payment retires from the loan's schedule settles what
    // the clock already recognized for it first; only the rest of the interest
    // paid is new to AssetsTotal, and the rest of the retired interest leaves
    // the budget. Then take the loan's new rate.
    Number recognizedConsumed{};
    if (accrualVault)
    {
        Number const retired = interestOutstandingBefore - loanInterestOutstanding(loanSle);
        Number const accrued = loanSle->at(sfAccruedInterest);
        if (retired > Number{})
            recognizedConsumed = accrued < retired ? accrued : retired;
        loanSle->at(sfAccruedInterest) = accrued - recognizedConsumed;

        Number const released = retired - recognizedConsumed;
        auto unearnedProxy = vaultSle->at(sfUnearnedInterest);
        if (released > Number{})
            unearnedProxy = *unearnedProxy > released ? *unearnedProxy - released : Number{};

        adjustAccrualRate(view, vaultSle, loanAccrualRate(loanSle, brokerSle) - rateBefore);
    }

    //------------------------------------------------------
    // LoanBroker object state changes
    view.update(brokerSle);

    Number const assetsAvailableBefore = *vaultSle->at(sfAssetsAvailable);
    Number const assetsTotalBefore = vaultSle->at(sfAssetsTotal);

    auto const deltas = loanPaymentDeltas(vaultSle, parts);
    // FixedPrecision never writes sfAssetsTotal directly, so assetsTotalDelta
    // (cash_basis's interestPaid) is unused here and only meaningful for
    // Legacy/CashBasis below. An accrual vault credits only the part of the
    // payment's interest the clock has not already recognized;
    // recognizedConsumed is zero on any other vault.
    Number const assetsTotalDelta =
        fixedPrecision ? kNumZero : deltas.assetsTotalDelta - recognizedConsumed;
    Number const debtTotalDelta = deltas.debtTotalDelta;
    STAmount const& totalPaidToVaultRounded = credits.toVault;
    Number const& totalPaidToBroker = credits.toBroker;

    JLOG(j.debug()) << "Loan Pay: principal paid: " << parts.principalPaid
                    << ", interest paid: " << parts.interestPaid << ", fee paid: " << parts.feePaid
                    << ", assets total delta: " << assetsTotalDelta
                    << ", debt total delta: " << debtTotalDelta
                    << ", scheduled interest delta: " << scheduledInterestDelta;

    // Decrease LoanBroker Debt by the amount paid, add the Loan value change
    // (which might be negative). debtTotalDelta may be negative, increasing the
    // debt
    XRPL_ASSERT_PARTS(
        isRounded(asset, debtTotalDelta, loanScale),
        "xrpl::LoanPay::settlePayment",
        "debtTotalDelta rounding good");
    // Despite our best efforts, it's possible for rounding errors to accumulate
    // in the loan broker's debt total on Legacy/CashBasis Vaults. This is because
    // the broker may have more than one loan with significantly different scales.
    adjustBrokerDebtTotal(brokerSle, vaultSle, -debtTotalDelta, vaultScale);

    //------------------------------------------------------
    // Vault object state changes
    view.update(vaultSle);

    if (fixedPrecision)
    {
        // AssetsDeployed drops by exactly the principal paid this payment,
        // taken from the Loan's own payment split rather than the
        // broker-side debtTotalDelta.
        // The Loan was unimpaired in preparePayment, so LossUnrealized stays within the
        // AssetsDeployed of the other Loans.
        // LCOV_EXCL_START
        if (auto const ter = adjustVaultBalances(
                vaultSle,
                {
                    .cash = totalPaidToVaultRounded,
                    .deployed = -parts.principalPaid,
                    .yield = scheduledInterestDelta,
                },
                j);
            !isTesSuccess(ter))
            return ter;
        // LCOV_EXCL_STOP
    }
    else
    {
        vaultSle->at(sfAssetsAvailable) += totalPaidToVaultRounded;
        vaultSle->at(sfAssetsTotal) += assetsTotalDelta;
    }

    // Move funds
    XRPL_ASSERT_PARTS(
        totalPaidToVaultRounded + totalPaidToBroker <= amount,
        "xrpl::LoanPay::settlePayment",
        "amount is sufficient");

    // A fee sent into a line shared with collateral is credited after the send, by what the line
    // gained.
    bool const sharedLine = loanCoverSharesCollateralLine(brokerSle, asset);
    bool const feeOnSharedLine = !sendBrokerFeeToOwner && payer != brokerPayee && sharedLine;
    if (!sendBrokerFeeToOwner && !feeOnSharedLine)
    {
        // If there is not enough first-loss capital, add the fee to First Loss
        // Cover Pool. FixedPrecision rounds the redirected fee at the
        // posterior cover scale; any sub-unit remainder is forgiven. The
        // broker can Withdraw the credited amount later or leave it for future
        // needs.
        loanAdjustCover(brokerSle, asset, totalPaidToBroker);
    }

    associateAsset(*loanSle, asset);
    associateAsset(*brokerSle, asset);
    associateAsset(*vaultSle, asset);

    // Duplicate some checks after rounding
    Number const assetsAvailableAfter = vaultSle->at(sfAssetsAvailable);
    Number const assetsTotalAfter = vaultSle->at(sfAssetsTotal);

    if (assetsAvailableAfter == assetsAvailableBefore)
    {
        // Credit rounded to zero. On FixedPrecision, if this payment also
        // closes the Loan (XLS-66 section 3.2.8's terminal exception), let
        // it through: AssetsDeployed (vault) and DebtTotal (broker) already
        // dropped by the exact remaining principal, and YieldUnrealized was already
        // reduced by this payment's scheduled interest, above. No cash moves for the sub-unit
        // remainder; the Vault forgives it. A non-terminal zero-credit payment is still rejected:
        // letting it through would change the Loan's schedule with no cash movement at all.
        if (fixedPrecision && loanSle->at(sfPaymentRemaining) == 0)
        {
            JLOG(j.debug()) << "LoanPay: terminal payment closed the Loan with a zero cash "
                               "credit; the sub-unit remainder is forgiven. Principal: "
                            << parts.principalPaid << ", Interest: " << parts.interestPaid;

            // Nothing moves for this terminal close when the sub-unit remainder is forgiven and
            // either no fee is owed or the fee goes to the broker owner who is also the borrower,
            // i.e. the owner would pay itself. Return before the transfer and its conservation
            // checks, since they assume some transfer happens.
            // A non-zero credit floored to the posterior grid always changes AssetsAvailable.
            // LCOV_EXCL_START
            if (totalPaidToVaultRounded == beast::kZero &&
                (totalPaidToBroker == beast::kZero || brokerPayee == payer))
            {
                return payLeaseOnPayoff(view, loanSle, j);
            }
            // LCOV_EXCL_STOP
        }
        else
        {
            JLOG(j.warn()) << "LoanPay: Vault assets available unchanged after rounding: "  //
                           << "Before: " << assetsAvailableBefore                           //
                           << ", After: " << assetsAvailableAfter                           //
                           << ", Credit: " << totalPaidToVaultRounded                       //
                           << ", Principal: " << parts.principalPaid                        //
                           << ", Interest: " << parts.interestPaid;
            return tecPRECISION_LOSS;
        }
    }
    if (!fixedPrecision && assetsTotalDelta != beast::kZero &&  // LCOV_EXCL_LINE
        assetsTotalAfter == assetsTotalBefore)                  // LCOV_EXCL_LINE
    {
        // Non-zero assetsTotalDelta with an unchanged assetsTotal indicates that
        // the actual value change rounded to zero. That should be impossible, but
        // I can't rule it out for extreme edge cases, so fail gracefully if it
        // happens.
        //
        // LCOV_EXCL_START
        JLOG(j.warn())
            << "LoanPay: Vault assets expected change, but unchanged after rounding: "  //
            << "Before: " << assetsTotalBefore                                          //
            << ", After: " << assetsTotalAfter                                          //
            << ", AssetsTotalDelta: " << assetsTotalDelta;
        return tecPRECISION_LOSS;
        // LCOV_EXCL_STOP
    }
    if (!fixedPrecision && assetsTotalDelta == beast::kZero &&  // LCOV_EXCL_LINE
        assetsTotalAfter != assetsTotalBefore)                  // LCOV_EXCL_LINE
    {
        // A change in assetsTotal when there was no assetsTotalDelta indicates
        // that something really weird happened. That should be flat out
        // impossible.
        //
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "LoanPay: Vault assets changed unexpectedly after rounding: "  //
                        << "Before: " << assetsTotalBefore                                //
                        << ", After: " << assetsTotalAfter                                //
                        << ", AssetsTotalDelta: " << assetsTotalDelta;
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }
    if (assetsAvailableAfter > assetsTotalAfter)
    {
        // Assets available are not allowed to be larger than assets total.
        // LCOV_EXCL_START
        JLOG(j.fatal()) << "LoanPay: Vault assets available must not be greater "
                           "than assets outstanding. Available: "
                        << assetsAvailableAfter << ", Total: " << assetsTotalAfter;
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    // These three values are used to check that funds are conserved after the transfers
    auto const accountBalanceBefore = conservationBalance(view, payer, asset, j);
    auto const vaultBalanceBefore = conservationBalance(view, vaultPseudoAccount, asset, j);
    auto const brokerBalanceBefore = payer == brokerPayee
        ? STAmount{asset, 0}
        : conservationBalance(view, brokerPayee, asset, j);

    // Only ledgers without the rule below reach these payee checks. Once it is in force
    // requireAuth can no longer reject a pseudo-account, so the whole block goes away with the
    // gate.
    bool const skipPayeeAuth = view.rules().enabled(fixCleanup3_4_0);

    // A zero credit reaches here only on a FixedPrecision Vault, which needs fixCleanup3_4_0.
    if (!skipPayeeAuth && totalPaidToVaultRounded != beast::kZero)  // LCOV_EXCL_LINE
    {
        if (auto const ter = requireAuth(view, asset, vaultPseudoAccount, AuthType::StrongAuth))
            return ter;
    }

    if (totalPaidToBroker != beast::kZero)
    {
        if (brokerPayee == payer)
        {
            // The broker may have deleted their holding. Recreate it if needed
            if (auto const ter = addEmptyHolding(
                    ctx, brokerPayee, brokerPayeeSle->at(sfBalance).value().xrp(), asset, j);
                ter && ter != tecDUPLICATE)
            {
                // ignore tecDUPLICATE. That means the holding already exists,
                // and is fine here
                return ter;
            }
        }
        if (!skipPayeeAuth)
        {
            if (auto const ter = requireAuth(view, asset, brokerPayee, AuthType::StrongAuth))
                return ter;
        }
    }

    // Preclaim checked the payer holds sfAmount, and a set-off pays from the collateral the
    // pseudo-account holds; every payee holding exists or was created above.
    // LCOV_EXCL_START
    if (auto const ter = sendPaymentCredits(
            view,
            brokerSle,
            payer,
            vaultPseudoAccount,
            totalPaidToVaultRounded,
            brokerPayee,
            totalPaidToBroker,
            feeOnSharedLine,
            j))
        return ter;
    // LCOV_EXCL_STOP

    // Check that funds are conserved
    auto const accountBalanceAfter = conservationBalance(view, payer, asset, j);
    auto const vaultBalanceAfter = conservationBalance(view, vaultPseudoAccount, asset, j);
    auto const brokerBalanceAfter = payer == brokerPayee
        ? STAmount{asset, 0}
        : conservationBalance(view, brokerPayee, asset, j);
    auto const balanceScale = [&] {
        // Find a reasonable scale to use for the balance comparisons.
        //
        // First find the minimum and maximum exponent of all the non-zero balances, before and
        // after. If min and max are equal, use that value. If they are not, use "max + 1" to reduce
        // rounding discrepancies without making the result meaningless. Cap the scale at
        // STAmount::kMaxOffset, just in case the numbers are all very large.
        std::vector<int> exponents;
        exponents.reserve(6);

        for (auto const& a : {
                 accountBalanceBefore,
                 vaultBalanceBefore,
                 brokerBalanceBefore,
                 accountBalanceAfter,
                 vaultBalanceAfter,
                 brokerBalanceAfter,
             })
        {
            // Exclude zeroes
            if (a != beast::kZero)
                exponents.push_back(a.exponent());
        }
        // LCOV_EXCL_START
        if (exponents.empty())
        {
            UNREACHABLE("xrpl::LoanPay::settlePayment : all zeroes");
            return 0;
        }
        // LCOV_EXCL_STOP
        auto const [minItr, maxItr] = std::ranges::minmax_element(exponents);
        auto const min = *minItr;
        auto const max = *maxItr;
        JLOG(j.trace()) << "Min scale: " << min << ", max scale: " << max;
        // IOU rounding can be interesting. We want all the balance checks to agree, but don't want
        // to round to such an extreme that it becomes meaningless.  e.g. Everything rounds to one
        // digit. So add 1 to the max (reducing the number of digits after the decimal point by 1)
        // if the scales are not already all the same.
        return std::min(min == max ? max : max + 1, STAmount::kMaxOffset);
    }();

    // No object changes are made below this point
    NumberRoundModeGuard const mg(Number::RoundingMode::ToNearest);

    auto const accountBalanceBeforeRounded = roundToScale(accountBalanceBefore, balanceScale);
    auto const vaultBalanceBeforeRounded = roundToScale(vaultBalanceBefore, balanceScale);
    auto const brokerBalanceBeforeRounded = roundToScale(brokerBalanceBefore, balanceScale);

    auto const totalBalanceBefore = accountBalanceBefore + vaultBalanceBefore + brokerBalanceBefore;
    auto const totalBalanceBeforeRounded = roundToScale(totalBalanceBefore, balanceScale);

    JLOG(j.trace()) << "Before: "  //
                    << "account " << Number(accountBalanceBeforeRounded) << " ("
                    << Number(accountBalanceBefore) << ")"
                    << ", vault " << Number(vaultBalanceBeforeRounded) << " ("
                    << Number(vaultBalanceBefore) << ")"
                    << ", broker " << Number(brokerBalanceBeforeRounded) << " ("
                    << Number(brokerBalanceBefore) << ")"
                    << ", total " << Number(totalBalanceBeforeRounded) << " ("
                    << Number(totalBalanceBefore) << ")";

    auto const accountBalanceAfterRounded = roundToScale(accountBalanceAfter, balanceScale);
    auto const vaultBalanceAfterRounded = roundToScale(vaultBalanceAfter, balanceScale);
    auto const brokerBalanceAfterRounded = roundToScale(brokerBalanceAfter, balanceScale);

    auto const totalBalanceAfter = accountBalanceAfter + vaultBalanceAfter + brokerBalanceAfter;
    auto const totalBalanceAfterRounded = roundToScale(totalBalanceAfter, balanceScale);

    JLOG(j.trace()) << "After: "  //
                    << "account " << Number(accountBalanceAfterRounded) << " ("
                    << Number(accountBalanceAfter) << ")"
                    << ", vault " << Number(vaultBalanceAfterRounded) << " ("
                    << Number(vaultBalanceAfter) << ")"
                    << ", broker " << Number(brokerBalanceAfterRounded) << " ("
                    << Number(brokerBalanceAfter) << ")"
                    << ", total " << Number(totalBalanceAfterRounded) << " ("
                    << Number(totalBalanceAfter) << ")";

    auto const accountBalanceChange = accountBalanceAfter - accountBalanceBefore;
    auto const vaultBalanceChange = vaultBalanceAfter - vaultBalanceBefore;
    auto const brokerBalanceChange = brokerBalanceAfter - brokerBalanceBefore;

    auto const totalBalanceChange = accountBalanceChange + vaultBalanceChange + brokerBalanceChange;
    auto const totalBalanceChangeRounded = roundToScale(totalBalanceChange, balanceScale);

    JLOG(j.trace()) << "Changes: "                                    //
                    << "account " << to_string(accountBalanceChange)  //
                    << ", vault " << to_string(vaultBalanceChange)    //
                    << ", broker " << to_string(brokerBalanceChange)  //
                    << ", total " << to_string(totalBalanceChangeRounded) << " ("
                    << Number(totalBalanceChange) << ")";

    // Each trust line rounds its own change to 16 digits, so a side can move by up to one unit
    // of its balance less or more than was sent. Integral assets move exactly.
    auto const roundingUnit = [&](STAmount const& before, STAmount const& after) {
        Number unit{0};
        if (asset.integral())
            return unit;
        for (auto const& balance : {before, after})
        {
            if (balance != beast::kZero)
                unit = std::max(unit, Number{1, balance.exponent()});
        }
        return unit;
    };
    Number const accountUnit = roundingUnit(accountBalanceBefore, accountBalanceAfter);
    Number const vaultUnit = roundingUnit(vaultBalanceBefore, vaultBalanceAfter);
    Number const brokerUnit = roundingUnit(brokerBalanceBefore, brokerBalanceAfter);

    // The sends conserve the three balances to within one unit of each, so the last test always
    // holds.
    // LCOV_EXCL_START
    bool const goodRounding = totalBalanceBeforeRounded == totalBalanceAfterRounded ||
        totalBalanceChangeRounded == beast::kZero ||
        abs(Number(totalBalanceChange)) <= accountUnit + vaultUnit + brokerUnit;
    // LCOV_EXCL_STOP
    if (totalBalanceBeforeRounded != totalBalanceAfterRounded)
    {
        JLOG((goodRounding ? j.debug() : j.warn()))
            << "Total rounded balances don't match"
            << (totalBalanceChangeRounded == beast::kZero ? ", but total changes do" : "");
    }
    if (totalBalanceChangeRounded != beast::kZero)
    {
        JLOG((goodRounding ? j.debug() : j.warn()))
            << "Total balance changes don't match"
            << (totalBalanceBeforeRounded == totalBalanceAfterRounded ? ", but total balances do"
                                                                      : "");
    }

    // Rounding for IOUs can be weird, so check a few different ways to show
    // that funds are conserved.
    XRPL_ASSERT_PARTS(
        goodRounding, "xrpl::LoanPay::settlePayment", "funds are conserved (with rounding)");

    XRPL_ASSERT_PARTS(
        // A payment below one unit of the payer's balance can round away on its trust line. A fee
        // the owner-borrower pays to itself does not leave its balance.
        accountBalanceAfter < accountBalanceBefore || payer == asset.getIssuer() ||
            (accountBalanceAfter == accountBalanceBefore &&
             totalPaidToVaultRounded + (brokerPayee == payer ? Number{0} : totalPaidToBroker) <=
                 accountUnit),
        "xrpl::LoanPay::settlePayment",
        "account balance decreased");
    XRPL_ASSERT_PARTS(
        // A broker owner may owe the issuer on a reciprocal IOU trust line, so
        // its stored balance can be negative. Pseudo-accounts cannot.
        vaultBalanceAfter >= beast::kZero &&
            (brokerBalanceAfter >= beast::kZero || (sendBrokerFeeToOwner && !asset.integral())),
        "xrpl::LoanPay::settlePayment",
        "non-negative vault and broker balances");
    XRPL_ASSERT_PARTS(
        vaultBalanceAfter >= vaultBalanceBefore,
        "xrpl::LoanPay::settlePayment",
        "vault balance did not decrease");
    XRPL_ASSERT_PARTS(
        brokerBalanceAfter >= brokerBalanceBefore,
        "xrpl::LoanPay::settlePayment",
        "broker balance did not decrease");
    XRPL_ASSERT_PARTS(
        // An IOU issuer's spendable balance does not change when it is paid, and a credit below
        // one unit of the payee's balance can round away on its trust line.
        vaultBalanceAfter > vaultBalanceBefore || brokerBalanceAfter > brokerBalanceBefore ||
            brokerPayee == asset.getIssuer() ||
            (Number(totalPaidToVaultRounded) <= vaultUnit && totalPaidToBroker <= brokerUnit),
        "xrpl::LoanPay::settlePayment",
        "vault and/or broker balance increased");

    return payLeaseOnPayoff(view, loanSle, j);
}

TER
LoanPay::doApply()
{
    auto const& tx = ctx_.tx;
    auto& view = ctx_.view();

    auto const amount = tx[sfAmount];

    auto const loanID = tx[sfLoanID];
    auto const loanSle = view.peek(keylet::loan(loanID));
    if (!loanSle)              // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const brokerID = loanSle->at(sfLoanBrokerID);

    // A collateral move changes only the Loan and the two balances. A deposit
    // may cure a margin call; a withdrawal clears a cured one before it moves.
    if (tx.isFlag(tfLoanCollateralDeposit) || tx.isFlag(tfLoanCollateralWithdraw))
    {
        auto const broker = view.read(keylet::loanBroker(brokerID));
        if (!broker)               // LCOV_EXCL_LINE
            return tefBAD_LEDGER;  // LCOV_EXCL_LINE
        bool const deposit = tx.isFlag(tfLoanCollateralDeposit);
        auto const vault = view.read(keylet::vault(broker->at(sfVaultID)));
        if (!vault)                // LCOV_EXCL_LINE
            return tefBAD_LEDGER;  // LCOV_EXCL_LINE
        Asset const vaultAsset = vault->at(sfAsset);
        if (!deposit)
            clearMarginCallIfCured(view, loanSle, broker, vaultAsset);
        // Preclaim checked the Borrower can post, or the pseudo-account return, the amount.
        // LCOV_EXCL_START
        if (auto const ter =
                loanCollateralTransfer(view, loanSle, broker, accountID_, amount, deposit, j_))
            return ter;
        // LCOV_EXCL_STOP
        if (deposit)
            clearMarginCallIfCured(view, loanSle, broker, vaultAsset);
        view.update(loanSle);
        return tesSUCCESS;
    }

    auto const brokerSle = view.peek(keylet::loanBroker(brokerID));
    if (!brokerSle)            // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE

    auto const vaultSle = view.peek(keylet::vault(brokerSle->at(sfVaultID)));
    if (!vaultSle)             // LCOV_EXCL_LINE
        return tefBAD_LEDGER;  // LCOV_EXCL_LINE
    auto const asset = *vaultSle->at(sfAsset);

    // A recovery repays the claims of a defaulted Loan and makes its own sends; it seizes
    // collateral for what it credits.
    if (tx.isFlag(tfLoanLiquidate) && loanSle->isFlag(lsfLoanDefault))
    {
        auto const terms = loanLiquidationTerms(view, loanSle, brokerSle, asset, amount, j_);
        if (!terms)                // LCOV_EXCL_LINE
            return terms.error();  // LCOV_EXCL_LINE
        auto const credits = loanRecoveryCredits(loanSle, vaultSle, brokerSle, terms->repay);
        // The seizure is priced from the credits, or from what the liquidator pays when the Vault
        // pseudo-account's holding lands lower.
        Number const paid = loanRecoveryPaid(view, vaultSle, brokerSle, credits);
        STAmount const seized = loanLiquidationSeizure(
            loanSle,
            brokerSle,
            terms->priceHigh,
            std::min(
                paid, Number{credits.toVault} + Number{credits.toVaultRest} + credits.toCover));
        if (!seizesDeliverMin(view, brokerSle, tx, seized, j_))
            return tecPATH_PARTIAL;
        // seizeCollateral fails only where loanCollateralTransfer's send, which preclaim's
        // canReturnCollateral covers, does.
        // LCOV_EXCL_START
        if (auto const ter = seizeCollateral(view, loanSle, brokerSle, accountID_, seized, j_))
            return ter;
        // LCOV_EXCL_STOP
        return loanMakeRecoveryPayment(view, loanSle, vaultSle, brokerSle, accountID_, credits, j_);
    }

    auto const setup = preparePayment(view, loanSle, brokerSle, vaultSle, j_);
    if (!setup)
        return setup.error();

    LoanPaymentType const paymentType = paymentTypeOf(tx);

    std::optional<LoanLiquidation> liquidation;
    if (tx.isFlag(tfLoanLiquidate))
    {
        // Without fixCleanup3_4_0 clearing the impairment moves sfNextPaymentDueDate, so the
        // eligibility and the seizure can differ from the ones preclaim checked.
        auto const terms = loanLiquidationTerms(view, loanSle, brokerSle, asset, amount, j_);
        if (!terms)
            return terms.error();
        liquidation = *terms;
    }

    // gcc counts cleanup branches for the conditional temporaries; they have no source condition.
    // LCOV_EXCL_START
    std::expected<LoanPaymentParts, TER> const paymentParts = liquidation
        ? loanMakeLiquidationPayment(
              view, loanSle, brokerSle, asset, liquidation->repay, liquidation->pastDue, j_)
        : loanMakePayment(asset, view, loanSle, brokerSle, amount, paymentType, j_);
    // LCOV_EXCL_STOP
    if (!paymentParts)
    {
        XRPL_ASSERT_PARTS(
            paymentParts.error(), "xrpl::LoanPay::doApply", "payment error is an error");
        return paymentParts.error();
    }

    // The liquidator receives collateral for the credits it pays; a fee paid to itself is not one.
    auto const credits = paymentCredits(*setup, vaultSle, brokerSle, *paymentParts);
    if (liquidation)
    {
        Number const paid = Number{credits.toVault} +
            (setup->brokerPayee == accountID_ ? kNumZero : credits.toBroker);
        STAmount const seized =
            loanLiquidationSeizure(loanSle, brokerSle, liquidation->priceHigh, paid);
        if (!seizesDeliverMin(view, brokerSle, tx, seized, j_))
            return tecPATH_PARTIAL;
        // seizeCollateral fails only where loanCollateralTransfer's send, which preclaim's
        // canReturnCollateral covers, does.
        // LCOV_EXCL_START
        if (auto const ter = seizeCollateral(view, loanSle, brokerSle, accountID_, seized, j_))
            return ter;
        // LCOV_EXCL_STOP
    }

    if (auto const ter = settlePayment(
            ctx_.getApplyViewContext(),
            *setup,
            credits,
            accountID_,
            amount,
            loanSle,
            brokerSle,
            vaultSle,
            *paymentParts,
            j_))
        return ter;

    // The payment that repays the Loan returns its collateral when the Borrower can receive it.
    if (loanSle->at(sfPaymentRemaining) == 0)
    {
        // loanReturnCollateral sends only after canReturnCollateral has passed.
        // LCOV_EXCL_START
        if (auto const ter = loanReturnCollateral(view, loanSle, brokerSle, j_))
            return ter;
        // LCOV_EXCL_STOP
        view.update(loanSle);
    }
    return tesSUCCESS;
}

void
LoanPay::visitInvariantEntry(bool, SLE::ConstRef, SLE::ConstRef)
{
    // No transaction-specific invariants yet (future work).
}

bool
LoanPay::finalizeInvariants(STTx const&, TER, XRPAmount, ReadView const&, beast::Journal const&)
{
    // No transaction-specific invariants yet (future work).
    return true;
}

//------------------------------------------------------------------------------

}  // namespace xrpl
