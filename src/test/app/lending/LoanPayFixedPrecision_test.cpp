#include <test/app/lending/LoanPayFixedPrecisionBase.h>
#include <test/app/lending/LoanTestBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl {

// LoanPay-focused FixedPrecision tests: AssetsDeployed tracking through
// payments, overpayment and early payoff, and the coarsened-vault scenarios
// where repeated late-interest payments push a FixedPrecision vault's live
// Scale past its base grid.
class LoanPayFixedPrecision_test : public LoanPayFixedPrecisionBase
{
    // Long enough that an extra loan's first payment is not yet due when the
    // coarsening loan goes late.
    static constexpr std::uint32_t kLongPaymentInterval = 1000 * 24 * 60 * 60;

    // The loans of the two fee tests below.
    static constexpr std::uint32_t kFeeTestPaymentTotal = 30;
    static constexpr std::uint32_t kFeeTestPaymentInterval = 60;
    static constexpr std::uint32_t kFeeTestGracePeriod = 60;

    // A dustBorrower trust line big enough to hold its small funded balance.
    static inline Number const kDustBorrowerTrustLimit{10};
    static inline Number const kDustBorrowerFunds{2};

    void
    testLendingAssetsDeployedPayments()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: LoanPay reduces AssetsDeployed by exactly the principal paid");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        Number const vaultDeposit{1'000};
        Number const loanPrincipal{300};
        std::uint32_t const paymentTotal = 2;
        Number const payment{150};

        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        auto const loanKeylet = openLoan(env, fixture, loanPrincipal, paymentTotal);

        env(pay(depositor, loanKeylet.key, asset(payment).value()));
        env.close();

        auto sle =
            expectVault(env, fixture.vaultKeylet, {.assetsDeployed = loanPrincipal - payment});
        if (!sle)
            return;
        checkVaultLoanSums(env, fixture, {loanKeylet}, "first payment");

        env(pay(depositor, loanKeylet.key, asset(payment).value()));
        env.close();

        sle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(sle))
            return;
        BEAST_EXPECT(sle->at(sfAssetsDeployed) == beast::kZero);
        BEAST_EXPECT(sle->at(sfAssetsTotal) == getAssetsTotal(sle));
        BEAST_EXPECT(sle->at(sfAssetsAvailable) == vaultDeposit);
        BEAST_EXPECT(sle->at(sfAssetsTotal) == vaultDeposit);
        checkVaultLoanSums(env, fixture, {loanKeylet}, "final payment");
    }

    void
    testLendingAssetsDeployedInterestPayoff()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: FixedPrecision vault with interest -- AssetsDeployed tracks "
            "PrincipalOutstanding "
            "through payoff");

        // Extra depositor funds cover the per-period rounding buffer.
        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] =
            setupIou(env, {.depositorTrust = 2'100, .ownerTrust = 2'000});

        Number const vaultDeposit{2'000};
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentTotal = 3;
        std::uint32_t const interestRatePercent = 5;
        // Generous 1-hour interval: payments below must not drift late.
        std::uint32_t const paymentInterval = 60 * 60;

        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        auto const loanKeylet = openLoan(
            env,
            fixture,
            loanPrincipal,
            paymentTotal,
            {
                .interestRate = percentageToTenthBips(interestRatePercent),
                .paymentInterval = paymentInterval,
            });

        auto const loanSle0 = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle0))
            return;
        // sfPeriodicPayment is the exact annuity payment; the amount due each period
        // is that value rounded Upward to the loan scale.
        Number const periodicPayment = loanSle0->at(sfPeriodicPayment);
        std::int32_t const loanScale = loanSle0->at(sfLoanScale);
        Number const periodicPaymentDue = roundPeriodicPayment(asset, periodicPayment, loanScale);

        auto const vaultSle0 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        // The vault pseudo-account's own balance, tracked apart from
        // AssetsAvailable to confirm they move together.
        Account const vaultAccount("vault", vaultSle0->at(sfAccount));
        env.memoize(vaultAccount);

        Number prevPrincipal = loanSle0->at(sfPrincipalOutstanding);
        Number prevAssetsDeployed = vaultSle0->at(sfAssetsDeployed);
        Number prevAvailable = vaultSle0->at(sfAssetsAvailable);
        Number prevVaultBalance = env.balance(vaultAccount, asset).value();
        BEAST_EXPECT(prevAssetsDeployed == prevPrincipal);

        for (std::uint32_t i = 0; i < paymentTotal; ++i)
        {
            env(pay(depositor, loanKeylet.key, asset(periodicPaymentDue).value()));
            env.close();

            auto const loanSle = env.le(loanKeylet);
            auto const vaultSle = env.le(fixture.vaultKeylet);
            if (!BEAST_EXPECT(loanSle) || !BEAST_EXPECT(vaultSle))
                return;

            Number const principal = loanSle->at(sfPrincipalOutstanding);
            Number const assetsDeployed = vaultSle->at(sfAssetsDeployed);
            Number const available = vaultSle->at(sfAssetsAvailable);
            Number const vaultBalance = env.balance(vaultAccount, asset).value();

            // AssetsDeployed tracks the single Loan's PrincipalOutstanding.
            BEAST_EXPECT(assetsDeployed == principal);
            BEAST_EXPECT(prevAssetsDeployed - assetsDeployed == prevPrincipal - principal);
            BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == getAssetsTotal(vaultSle));
            BEAST_EXPECT(available - prevAvailable == vaultBalance - prevVaultBalance);
            checkVaultLoanSums(
                env, fixture, {loanKeylet}, "interest payoff period " + std::to_string(i));

            prevPrincipal = principal;
            prevAssetsDeployed = assetsDeployed;
            prevAvailable = available;
            prevVaultBalance = vaultBalance;
        }

        BEAST_EXPECT(prevAssetsDeployed == beast::kZero);
        BEAST_EXPECT(prevPrincipal == beast::kZero);
    }

    void
    testLendingAssetsDeployedOverpayment()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: LoanPay overpayment reduces AssetsDeployed by the full principal reduction");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        Number const vaultDeposit{1'000};
        Number const loanPrincipal{500};
        std::uint32_t const paymentTotal = 5;
        Number const periodicPayment = loanPrincipal / paymentTotal;
        // Overpay well beyond one periodic payment.
        Number const overpayAmount = periodicPayment * 3;

        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        // tfLoanOverpayment marks the loan as accepting overpayments.
        auto const loanKeylet =
            openLoan(env, fixture, loanPrincipal, paymentTotal, {.flags = tfLoanOverpayment});

        auto const loanSleBefore = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        Number const principalBefore = loanSleBefore->at(sfPrincipalOutstanding);

        auto vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        Number const assetsDeployedBefore = vaultSle->at(sfAssetsDeployed);
        BEAST_EXPECT(assetsDeployedBefore == principalBefore);

        env(pay(depositor, loanKeylet.key, asset(overpayAmount).value(), tfLoanOverpayment));
        env.close();

        auto const loanSleAfter = env.le(loanKeylet);
        vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(vaultSle))
            return;
        Number const principalAfter = loanSleAfter->at(sfPrincipalOutstanding);
        Number const assetsDeployedAfter = vaultSle->at(sfAssetsDeployed);

        // The overpayment paid down more than one periodic payment.
        BEAST_EXPECT(principalBefore - principalAfter > periodicPayment);
        BEAST_EXPECT(assetsDeployedAfter == principalAfter);
        BEAST_EXPECT(
            assetsDeployedBefore - assetsDeployedAfter == principalBefore - principalAfter);
        BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == getAssetsTotal(vaultSle));
        checkVaultLoanSums(env, fixture, {loanKeylet}, "overpayment");
    }

    void
    testLendingAssetsDeployedEarlyFullPayoff()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: tfLoanFullPayment zeroes one Loan's contribution to AssetsDeployed, leaving "
            "another loan's principal");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        Number const vaultDeposit{1'000};
        Number const principalA{300};
        std::uint32_t const paymentTotalA = 3;
        Number const principalB{200};
        std::uint32_t const paymentTotalB = 2;

        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        auto const loanAKeylet = openLoan(env, fixture, principalA, paymentTotalA);
        auto const loanBKeylet = openLoan(env, fixture, principalB, paymentTotalB);

        auto vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(vaultSle->at(sfAssetsDeployed) == principalA + principalB);
        checkVaultLoanSums(env, fixture, {loanAKeylet, loanBKeylet}, "early payoff, before payoff");

        auto const loanASle = env.le(loanAKeylet);
        if (!BEAST_EXPECT(loanASle))
            return;
        Number const principalABefore = loanASle->at(sfPrincipalOutstanding);

        env(pay(depositor, loanAKeylet.key, asset(principalABefore).value(), tfLoanFullPayment));
        env.close();

        auto const loanASleAfter = env.le(loanAKeylet);
        vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(loanASleAfter) || !BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(loanASleAfter->at(sfPrincipalOutstanding) == beast::kZero);
        BEAST_EXPECT(loanASleAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(vaultSle->at(sfAssetsDeployed) == principalB);
        BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == getAssetsTotal(vaultSle));
        checkVaultLoanSums(env, fixture, {loanAKeylet, loanBKeylet}, "early payoff, after payoff");
    }

    void
    testLendingAssetsDeployedIntegralAsset()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: MPT (integral asset) FixedPrecision vault -- AssetsDeployed tracks "
            "PrincipalOutstanding through payoff");

        // Extra depositor funds cover the per-period rounding buffer.
        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] =
            setupMpt(env, {.maxAmt = 100'000, .withDepositor = true, .holderFunds = 2'100});

        Number const vaultDeposit{2'000};
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentTotal = 3;
        std::uint32_t const interestRatePercent = 5;
        // Generous 1-hour interval: payments below must not drift late.
        std::uint32_t const paymentInterval = 60 * 60;

        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        auto const loanKeylet = openLoan(
            env,
            fixture,
            loanPrincipal,
            paymentTotal,
            {
                .interestRate = percentageToTenthBips(interestRatePercent),
                .paymentInterval = paymentInterval,
            });

        auto const loanSle0 = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle0))
            return;
        // As in testLendingAssetsDeployedInterestPayoff: the amount due each period is
        // the annuity payment rounded Upward to the loan scale.
        Number const periodicPayment = loanSle0->at(sfPeriodicPayment);
        std::int32_t const loanScale = loanSle0->at(sfLoanScale);
        Number const periodicPaymentDue = roundPeriodicPayment(asset, periodicPayment, loanScale);

        auto const vaultSle0 = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        Account const vaultAccount("vault", vaultSle0->at(sfAccount));
        env.memoize(vaultAccount);

        Number prevPrincipal = loanSle0->at(sfPrincipalOutstanding);
        Number prevAssetsDeployed = vaultSle0->at(sfAssetsDeployed);
        Number prevAvailable = vaultSle0->at(sfAssetsAvailable);
        Number prevVaultBalance = env.balance(vaultAccount, asset).value();
        BEAST_EXPECT(prevAssetsDeployed == prevPrincipal);

        for (std::uint32_t i = 0; i < paymentTotal; ++i)
        {
            env(pay(depositor, loanKeylet.key, asset(periodicPaymentDue).value()));
            env.close();

            auto const loanSle = env.le(loanKeylet);
            auto const vaultSle = env.le(fixture.vaultKeylet);
            if (!BEAST_EXPECT(loanSle) || !BEAST_EXPECT(vaultSle))
                return;

            Number const principal = loanSle->at(sfPrincipalOutstanding);
            Number const assetsDeployed = vaultSle->at(sfAssetsDeployed);
            Number const available = vaultSle->at(sfAssetsAvailable);
            Number const vaultBalance = env.balance(vaultAccount, asset).value();

            BEAST_EXPECT(assetsDeployed == principal);
            BEAST_EXPECT(prevAssetsDeployed - assetsDeployed == prevPrincipal - principal);
            BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == getAssetsTotal(vaultSle));
            BEAST_EXPECT(available - prevAvailable == vaultBalance - prevVaultBalance);
            checkVaultLoanSums(
                env, fixture, {loanKeylet}, "integral asset payoff period " + std::to_string(i));

            prevPrincipal = principal;
            prevAssetsDeployed = assetsDeployed;
            prevAvailable = available;
            prevVaultBalance = vaultBalance;
        }

        BEAST_EXPECT(prevAssetsDeployed == beast::kZero);
        BEAST_EXPECT(prevPrincipal == beast::kZero);
    }

    void
    testLateInterestCoarsensVault()
    {
        using namespace test::jtx;

        testcase("Lending: paid late interest coarsens a FixedPrecision vault's live scale");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        auto const coarsened = coarsenVault(env, owner, depositor, asset);

        auto const vaultSle = env.le(coarsened.fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(getVaultScale(vaultSle) > getVaultBaseScale(vaultSle));
        checkVaultLoanSums(env, coarsened, "testLateInterestCoarsensVault");
    }

    void
    testCoarsenedVaultCreditFlooring()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("Lending: on a coarsened vault, a payment's vault credit floors at the live unit");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        // otherPrincipal is not a multiple of the coarsened live unit (1e-9 at Scale
        // 10; the loan's own scale is 1e-10), so its principal payment floors when
        // credited.
        Number const otherPrincipal{1234'0000000007LL, -10};
        auto const coarsened = coarsenVault(
            env, owner, depositor, asset, {.extraLoans = {ExtraLoan{.principal = otherPrincipal}}});
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& otherLoanKeylet = coarsened.loanKeylets[1];

        auto const vaultSleBefore = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleBefore))
            return;
        BEAST_EXPECT(getVaultScale(vaultSleBefore) > getVaultBaseScale(vaultSleBefore));

        auto const loanSleBefore = env.le(otherLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        Number const principalBefore = loanSleBefore->at(sfPrincipalOutstanding);
        auto const before = snapshotVault(env, vaultKeylet, asset);

        // The first installment is overdue by now, but this loan's LateInterestRate
        // is 0, so the late flag adds no penalty.
        env(pay(depositor, otherLoanKeylet.key, asset(otherPrincipal).value(), tfLoanLatePayment));
        env.close();

        auto const vaultSleAfter = env.le(vaultKeylet);
        auto const loanSleAfter = env.le(otherLoanKeylet);
        if (!BEAST_EXPECT(vaultSleAfter) || !BEAST_EXPECT(loanSleAfter))
            return;
        Number const principalAfter = loanSleAfter->at(sfPrincipalOutstanding);
        auto const after = snapshotVault(env, vaultKeylet, asset);
        Number const principalPaid = principalBefore - principalAfter;

        BEAST_EXPECT(
            after.available - before.available == after.vaultBalance - before.vaultBalance);
        BEAST_EXPECT(before.assetsDeployed - after.assetsDeployed == principalPaid);
        // Stored AssetsTotal <= derived, within one live unit.
        Number const derived = getAssetsTotal(vaultSleAfter);
        Number const stored = vaultSleAfter->at(sfAssetsTotal);
        Number const liveUnit{1, getVaultScale(vaultSleAfter)};
        BEAST_EXPECT(stored <= derived);
        BEAST_EXPECT(derived - stored < liveUnit);
        BEAST_EXPECT(Number(vaultSleAfter->at(sfAssetsAvailable)) <= stored);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultCreditFlooring");
    }

    void
    testCoarseningPaymentCreditNeverExceedsPaid()
    {
        using namespace test::jtx;

        testcase(
            "Lending: the payment that coarsens a vault credits no more than principal plus "
            "interest paid");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        // depositor is both the vault's sole depositor and the coarsening loan's
        // borrower, and the only transaction between the deposit and the
        // coarsening late payment is the deposit itself (known amount), so the
        // rest of depositor's balance change across coarsenVault is exactly what
        // the late payment moved: principalPaid + interestPaid (this loan has no
        // service fee). Likewise the pseudo-account only ever receives the
        // deposit and that payment's vault credit.
        Number const depositorBalanceBefore = env.balance(depositor, asset).value();
        CoarsenParams const params{};

        auto const coarsened = coarsenVault(env, owner, depositor, asset, params);
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;

        auto const vaultSleAfter = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleAfter))
            return;
        BEAST_EXPECT(getVaultScale(vaultSleAfter) > getVaultBaseScale(vaultSleAfter));

        Number const depositorBalanceAfter = env.balance(depositor, asset).value();
        Number const rawPaid =
            (depositorBalanceBefore - depositorBalanceAfter) - params.depositAmount;

        test::jtx::Account const vaultAccount("vault", vaultSleAfter->at(sfAccount));
        env.memoize(vaultAccount);
        Number const vaultBalanceAfter = env.balance(vaultAccount, asset).value();
        Number const credit = vaultBalanceAfter - params.depositAmount;

        // N1: creditToPosteriorScale used to build the returned STAmount under
        // the caller's ambient (ToNearest) mode instead of roundingMode, so a
        // 17-digit flooredSum - reference could round up and credit more than
        // was actually paid.
        BEAST_EXPECT(credit <= rawPaid);
        BEAST_EXPECT(Number(vaultSleAfter->at(sfAssetsAvailable)) == vaultBalanceAfter);

        checkVaultLoanSums(env, coarsened, "testCoarseningPaymentCreditNeverExceedsPaid");
    }

    void
    testCoarsenedVaultSubUnitRemainderPayments()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: sub-unit remainder payments on a coarsened vault (terminal closes with a "
            "zero credit; non-terminal is rejected)");

        Env env(*this, features());
        auto const accounts = setupCoarsenIou(env);
        auto const& [issuer, owner, depositor, asset] = accounts;
        // dustBorrower holds a small balance so a sub-1e-9 debit registers; see
        // ExtraLoan::borrower.
        Account const dustBorrower{"dustBorrower"};
        Number const dustBorrowerTrustLimit{10};
        Number const dustBorrowerFunds{1};
        fundIouHolder(env, dustBorrower, accounts, dustBorrowerTrustLimit, dustBorrowerFunds);

        Number const overpayPrincipal{1'000};
        // Half a live unit once coarsened (1e-9 at Scale 10).
        Number const dust{5, -10};
        // Three payments of 3e-10 each: below the live unit, but non-terminal
        // because two payments remain.
        Number const nonTerminalPrincipal{9, -10};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = overpayPrincipal,
                            .flags = tfLoanOverpayment,
                            .paymentTotal = 2,
                            // Long enough that its first payment is not yet due, so it can be paid
                            // as a plain overpayment.
                            .paymentInterval = kLongPaymentInterval,
                        },
                        ExtraLoan{
                            .principal = nonTerminalPrincipal,
                            .paymentTotal = 3,
                            .paymentInterval = kLongPaymentInterval,
                            .borrower = dustBorrower,
                        },
                    },
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& loanKeylet = coarsened.loanKeylets[1];
        auto const& nonTerminalLoanKeylet = coarsened.loanKeylets[2];

        auto const vaultSle0 = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSle0))
            return;
        BEAST_EXPECT(getVaultScale(vaultSle0) > getVaultBaseScale(vaultSle0));
        Number const liveUnit{1, getVaultScale(vaultSle0)};
        BEAST_EXPECT(dust < liveUnit);

        env(pay(
            depositor, loanKeylet.key, asset(overpayPrincipal - dust).value(), tfLoanOverpayment));
        env.close();

        auto const loanSleMid = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSleMid))
            return;
        Number const principalMid = loanSleMid->at(sfPrincipalOutstanding);
        std::uint32_t const paymentRemainingMid = loanSleMid->at(sfPaymentRemaining);
        BEAST_EXPECT(paymentRemainingMid == 1);
        BEAST_EXPECT(principalMid < liveUnit);
        BEAST_EXPECT(principalMid > beast::kZero);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultSubUnitRemainderPayments (mid)");

        auto const mid = snapshotVault(env, vaultKeylet, asset);
        auto const brokerSleMid = env.le(coarsened.fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSleMid))
            return;
        Number const brokerDebtMid = brokerSleMid->at(sfDebtTotal);

        auto const brokerKeylet = coarsened.fixture.brokerKeylet;

        // Terminal payment: the cash credit rounds to zero but the Loan still
        // closes. With no fees, both legs are zero, taking LoanPay's terminal-close
        // path.
        env(pay(depositor, loanKeylet.key, asset(Number{1}).value()), Ter(tesSUCCESS));
        env.close();

        auto const loanSleAfter = env.le(loanKeylet);
        auto const brokerSleAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(brokerSleAfter))
            return;

        BEAST_EXPECT(loanSleAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanSleAfter->at(sfPrincipalOutstanding) == beast::kZero);
        auto const after = snapshotVault(env, vaultKeylet, asset);
        Number const brokerDebtAfter = brokerSleAfter->at(sfDebtTotal);

        BEAST_EXPECT(mid.assetsDeployed - after.assetsDeployed == principalMid);
        BEAST_EXPECT(brokerDebtMid - brokerDebtAfter == principalMid);
        // No cash reaches the vault.
        BEAST_EXPECT(after.available == mid.available);
        BEAST_EXPECT(after.vaultBalance == mid.vaultBalance);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultSubUnitRemainderPayments (terminal)");

        // Non-terminal: the first of 3 payments (3e-10) is below the live unit with
        // 2 remaining, so its credit rounds to zero and the payment is rejected.
        auto const nonTerminalLoanBefore = env.le(nonTerminalLoanKeylet);
        if (!BEAST_EXPECT(nonTerminalLoanBefore))
            return;
        BEAST_EXPECT(nonTerminalLoanBefore->at(sfPaymentRemaining) == 3);
        Number const nonTerminalPrincipalBefore = nonTerminalLoanBefore->at(sfPrincipalOutstanding);
        auto const vaultSleBeforeNT2 = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleBeforeNT2))
            return;

        // Pay exactly one period's due (nonTerminalPrincipal / 3); a larger amount
        // would sweep all 3 tiny periods and make the payment terminal. The credit
        // only floors if AssetsAvailable itself is coarsened, which the 800-day
        // overdue period arranges.
        env(pay(dustBorrower, nonTerminalLoanKeylet.key, asset(nonTerminalPrincipal / 3).value()),
            Ter(tecPRECISION_LOSS));
        env.close();

        auto const nonTerminalLoanAfter = env.le(nonTerminalLoanKeylet);
        auto const vaultSleAfterNT2 = env.le(vaultKeylet);
        if (!BEAST_EXPECT(nonTerminalLoanAfter) || !BEAST_EXPECT(vaultSleAfterNT2))
            return;
        BEAST_EXPECT(nonTerminalLoanAfter->at(sfPaymentRemaining) == 3);
        BEAST_EXPECT(
            Number(nonTerminalLoanAfter->at(sfPrincipalOutstanding)) == nonTerminalPrincipalBefore);
        BEAST_EXPECT(
            Number(vaultSleAfterNT2->at(sfAssetsAvailable)) ==
            Number(vaultSleBeforeNT2->at(sfAssetsAvailable)));

        checkVaultLoanSums(
            env, coarsened, "testCoarsenedVaultSubUnitRemainderPayments (non-terminal rejection)");
    }

    void
    testCoarsenedVaultTerminalCloseWithFee()
    {
        using namespace test::jtx;
        using namespace loan;

        // The dust principal floors to a zero vault credit, but the flat service
        // fee is non-zero and goes to the broker owner. It is also the terminal
        // payment. Nothing moves when the owner is also the borrower (the owner
        // would pay itself). Otherwise the fee is sent, and each trust line
        // rounds its own side: a fee below one unit of the borrower's or the
        // owner's balance is lost on that side.
        struct Row
        {
            char const* name = nullptr;
            bool ownerIsBorrower = false;
            bool ownerIsIssuer = false;
            Number fee{1};
            // Extra USD paid to the owner or the borrower before the payment.
            Number ownerFunds{0};
            Number borrowerFunds{0};
            // The issuer's own limit on the owner's trust line.
            Number issuerLimitOnOwner{0};
            // USD the owner owes the issuer, leaving the owner's balance negative.
            Number ownerOwes{0};
            bool borrowerPays = true;
            bool ownerReceives = true;
        };
        Number const smallFee{1, -10};
        // At 1e7 a 16-digit balance cannot hold a 1e-10 change.
        Number const largeFunds{10'000'000};
        Row const rows[] = {
            {
                .name = "Lending: terminal close with a zero vault credit but a non-zero fee needs "
                        "no exemption",
            },
            {
                .name =
                    "Lending: terminal close with a zero vault credit and a fee the broker owner "
                    "pays to itself moves nothing",
                .ownerIsBorrower = true,
                .ownerFunds = Number{10},
                .borrowerPays = false,
                .ownerReceives = false,
            },
            {
                .name = "Lending: terminal close with a zero vault credit and a fee that rounds "
                        "away on the broker owner's trust line is lost",
                .fee = smallFee,
                .ownerFunds = largeFunds,
                .ownerReceives = false,
            },
            {
                .name = "Lending: terminal close with a zero vault credit and a fee that rounds "
                        "away on the borrower's trust line is not debited",
                .fee = smallFee,
                .borrowerFunds = largeFunds,
                .borrowerPays = false,
            },
            {
                .name = "Lending: terminal close with a zero vault credit pays a small fee to an "
                        "owner whose trust line has a large issuer limit",
                .fee = smallFee,
                .issuerLimitOnOwner = largeFunds,
            },
            {
                .name = "Lending: terminal close with a zero vault credit pays the fee to an "
                        "issuer that owns the broker",
                .ownerIsIssuer = true,
            },
            {
                .name = "Lending: terminal close with a zero vault credit pays the fee to an "
                        "owner with a negative balance",
                .issuerLimitOnOwner = Number{1'000},
                .ownerOwes = Number{100},
            },
        };
        for (auto const& row : rows)
        {
            testcase(row.name);

            Env env(*this, features());
            auto const accounts = setupCoarsenIou(env);
            auto const& [issuer, holderOwner, depositor, asset] = accounts;
            Account const& owner = row.ownerIsIssuer ? issuer : holderOwner;
            Account const dustBorrower{"dustBorrower"};
            fundIouHolder(env, dustBorrower, accounts, kDustBorrowerTrustLimit, kDustBorrowerFunds);
            Account const& borrower = row.ownerIsBorrower ? owner : dustBorrower;

            Number const dustPrincipal{9, -10};
            Number const fee = row.fee;
            auto const coarsened = coarsenVault(
                env,
                owner,
                depositor,
                asset,
                {
                    .extraLoans =
                        {
                            ExtraLoan{
                                .principal = dustPrincipal,
                                .paymentTotal = 1,
                                .paymentInterval = kLongPaymentInterval,
                                .borrower = borrower,
                                .serviceFee = fee,
                            },
                        },
                });
            auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
            auto const& feeLoanKeylet = coarsened.loanKeylets[1];

            auto const vaultSleBefore = env.le(vaultKeylet);
            if (!BEAST_EXPECT(vaultSleBefore))
                return;
            BEAST_EXPECT(getVaultScale(vaultSleBefore) > getVaultBaseScale(vaultSleBefore));

            for (auto const& [holder, funds] :
                 {std::pair{&owner, row.ownerFunds}, std::pair{&borrower, row.borrowerFunds}})
            {
                if (funds == beast::kZero)
                    continue;
                // Keep the default 1,000 limit's headroom.
                env(trust(*holder, asset(funds + Number{1'000})));
                env(test::jtx::pay(issuer, *holder, asset(funds)));
                env.close();
            }
            if (row.issuerLimitOnOwner != beast::kZero)
            {
                env(trust(issuer, PrettyAsset{owner["USD"]}(row.issuerLimitOnOwner)));
                env.close();
            }
            if (row.ownerOwes != beast::kZero)
            {
                env(test::jtx::pay(owner, issuer, PrettyAsset{owner["USD"]}(row.ownerOwes)));
                env.close();
                BEAST_EXPECT(env.balance(owner, asset).value() == -row.ownerOwes);
            }

            auto const before = snapshotVault(env, vaultKeylet, asset);
            Number const ownerBalanceBefore = env.balance(owner, asset).value();
            Number const borrowerBalanceBefore = env.balance(borrower, asset).value();

            auto const loanSleBefore = env.le(feeLoanKeylet);
            if (!BEAST_EXPECT(loanSleBefore))
                return;
            BEAST_EXPECT(loanSleBefore->at(sfPaymentRemaining) == 1);

            env(pay(borrower, feeLoanKeylet.key, asset(dustPrincipal + fee).value()));
            env.close();

            auto const loanSleAfter = env.le(feeLoanKeylet);
            auto const vaultSleAfter = env.le(vaultKeylet);
            if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(vaultSleAfter))
                return;
            BEAST_EXPECT(loanSleAfter->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(loanSleAfter->at(sfPrincipalOutstanding) == beast::kZero);

            auto const after = snapshotVault(env, vaultKeylet, asset);
            Number const ownerBalanceAfter = env.balance(owner, asset).value();
            Number const borrowerBalanceAfter = env.balance(borrower, asset).value();

            // No vault credit. The issuer holds no balance of its own to check.
            BEAST_EXPECT(after.available == before.available);
            BEAST_EXPECT(after.vaultBalance == before.vaultBalance);
            if (!row.ownerIsBorrower)
            {
                BEAST_EXPECT(
                    borrowerBalanceBefore - borrowerBalanceAfter ==
                    (row.borrowerPays ? fee : Number{0}));
            }
            if (!row.ownerIsIssuer)
            {
                BEAST_EXPECT(
                    ownerBalanceAfter - ownerBalanceBefore ==
                    (row.ownerReceives ? fee : Number{0}));
            }

            checkVaultLoanSums(env, coarsened, row.name);
        }
    }

    void
    testCoarsenedVaultTerminalCloseFeeToCoverFloorsToZero()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: terminal close with zero vault credit and a fee redirected to cover that "
            "itself floors to zero still succeeds");

        Env env(*this, features());
        // The owner needs funds for the cover deposit.
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = 30'000'000,
                .ownerTrust = 1'000'000,
                .depositorFunds = 10'000'000,
                .ownerFunds = 900'000,
            });
        auto const& [issuer, owner, depositor, asset] = accounts;
        Account const dustBorrower{"dustBorrower"};
        fundIouHolder(env, dustBorrower, accounts, kDustBorrowerTrustLimit, kDustBorrowerFunds);

        // Both the dust principal and the dust fee are on the vault's base
        // grid (1e-10). CoverAvailable is first pushed past 1e6, so its grid
        // is 1e-9 and creditToPosteriorBrokerCoverScale floors the dust fee
        // credit to zero too: the payment takes the both-legs-zero
        // terminal-close path, through the cover branch instead of the owner
        // branch.
        //
        // A cover deposit stops at the Open limit (9e5 at Scale 10), so the
        // rest comes from a large service fee redirected into cover.
        Number const dustPrincipal{9, -10};
        Number const dustFee{1, -10};
        Number const coverDeposit{899'999};
        Number const bigFee{200'000};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = dustPrincipal,
                            .paymentTotal = 1,
                            .paymentInterval = kLongPaymentInterval,
                            .borrower = dustBorrower,
                            .serviceFee = dustFee,
                        },
                        ExtraLoan{
                            .principal = Number{1},
                            .paymentTotal = 1,
                            .paymentInterval = kLongPaymentInterval,
                            .serviceFee = bigFee,
                        },
                    },
                .coverDeposit = coverDeposit,
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& brokerKeylet = coarsened.fixture.brokerKeylet;
        auto const& feeLoanKeylet = coarsened.loanKeylets[1];
        auto const& bigFeeLoanKeylet = coarsened.loanKeylets[2];

        // Deep-freeze the broker owner, now that the vault/broker/loans are
        // already originated, so the fees cannot be sent directly to them;
        // they are redirected into CoverAvailable instead
        // (sendBrokerFeeToOwner == false).
        env(trust(issuer, asset(0), owner, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        env(pay(depositor, bigFeeLoanKeylet.key, asset(Number{1} + bigFee).value()));
        env.close();

        auto const vaultSleBefore = env.le(vaultKeylet);
        auto const brokerSleBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(vaultSleBefore) || !BEAST_EXPECT(brokerSleBefore))
            return;
        BEAST_EXPECT(getVaultScale(vaultSleBefore) > getVaultBaseScale(vaultSleBefore));
        Number const coverAvailableBefore = brokerSleBefore->at(sfCoverAvailable);
        BEAST_EXPECT(coverAvailableBefore == coverDeposit + bigFee);
        BEAST_EXPECT(coverAvailableBefore > Number(1, 6));

        auto const before = snapshotVault(env, vaultKeylet, asset);

        auto const loanSleBefore = env.le(feeLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        BEAST_EXPECT(loanSleBefore->at(sfPaymentRemaining) == 1);

        env(pay(dustBorrower, feeLoanKeylet.key, asset(dustPrincipal + dustFee).value()));
        env.close();

        auto const loanSleAfter = env.le(feeLoanKeylet);
        auto const brokerSleAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(brokerSleAfter))
            return;
        BEAST_EXPECT(loanSleAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanSleAfter->at(sfPrincipalOutstanding) == beast::kZero);

        auto const after = snapshotVault(env, vaultKeylet, asset);
        Number const coverAvailableAfter = brokerSleAfter->at(sfCoverAvailable);

        // Both credit legs floor to zero, and the loan still closes.
        BEAST_EXPECT(after.available == before.available);
        BEAST_EXPECT(after.vaultBalance == before.vaultBalance);
        BEAST_EXPECT(coverAvailableAfter == coverAvailableBefore);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultTerminalCloseFeeToCoverFloorsToZero");
    }

    void
    testCoarsenedVaultTerminalCloseFeeToCoverNonZero()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: terminal close with zero vault credit and a non-zero fee redirected to "
            "cover moves CoverAvailable and the broker pseudo-account by the same amount");

        Env env(*this, features());
        auto const accounts = setupCoarsenIou(env);
        auto const& [issuer, owner, depositor, asset] = accounts;
        Account const dustBorrower{"dustBorrower"};
        fundIouHolder(env, dustBorrower, accounts, kDustBorrowerTrustLimit, kDustBorrowerFunds);

        Number const dustPrincipal{9, -10};
        Number const fee{1};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = dustPrincipal,
                            .paymentTotal = 1,
                            .paymentInterval = kLongPaymentInterval,
                            .borrower = dustBorrower,
                            .serviceFee = fee,
                        },
                    },
            });
        auto const& brokerKeylet = coarsened.fixture.brokerKeylet;
        auto const& feeLoanKeylet = coarsened.loanKeylets[1];

        // Deep-freeze the broker owner, now that the vault/broker/loan are
        // already originated, so the upcoming terminal payment's fee is
        // redirected into CoverAvailable (sendBrokerFeeToOwner == false). The
        // fee itself is large enough not to floor to zero on the broker's
        // cover grid.
        env(trust(issuer, asset(0), owner, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        auto const brokerSleBefore = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSleBefore))
            return;
        Number const coverAvailableBefore = brokerSleBefore->at(sfCoverAvailable);
        auto const brokerAccountId = brokerSleBefore->at(sfAccount);
        Number const brokerPseudoBalanceBefore =
            env.balance(Account{"brokerPseudo", brokerAccountId}, asset).value();

        auto const loanSleBefore = env.le(feeLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        BEAST_EXPECT(loanSleBefore->at(sfPaymentRemaining) == 1);

        env(pay(dustBorrower, feeLoanKeylet.key, asset(dustPrincipal + fee).value()));
        env.close();

        auto const loanSleAfter = env.le(feeLoanKeylet);
        auto const brokerSleAfter = env.le(brokerKeylet);
        if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(brokerSleAfter))
            return;
        BEAST_EXPECT(loanSleAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanSleAfter->at(sfPrincipalOutstanding) == beast::kZero);

        Number const coverAvailableAfter = brokerSleAfter->at(sfCoverAvailable);
        Number const coverDelta = coverAvailableAfter - coverAvailableBefore;
        BEAST_EXPECT(coverDelta > beast::kZero);

        Number const brokerPseudoBalanceAfter =
            env.balance(Account{"brokerPseudo", brokerAccountId}, asset).value();
        BEAST_EXPECT(brokerPseudoBalanceAfter - brokerPseudoBalanceBefore == coverDelta);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultTerminalCloseFeeToCoverNonZero");
    }

    void
    testCoarsenedVaultCreditKeepsAvailableGridDigit()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: on a vault where AssetsAvailable's grid is finer than AssetsTotal's, a "
            "payment keeps the digit AA can hold");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        // otherPrincipal is off-grid at 1e-10. With overdueDays=200 the vault's
        // getVaultScale coarsens to -9 while AssetsAvailable (~723,562) stays exactly
        // representable at the base grid -10.
        Number const otherPrincipal{1234'0000000007LL, -10};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {.extraLoans = {ExtraLoan{.principal = otherPrincipal}}, .overdueDays = 200});
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& otherLoanKeylet = coarsened.loanKeylets[1];

        auto const vaultSleBefore = env.le(vaultKeylet);
        if (!BEAST_EXPECT(vaultSleBefore))
            return;
        BEAST_EXPECT(getVaultScale(vaultSleBefore) > getVaultBaseScale(vaultSleBefore));

        auto const before = snapshotVault(env, vaultKeylet, asset);

        auto const loanSleBefore = env.le(otherLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        Number const principalBefore = loanSleBefore->at(sfPrincipalOutstanding);

        env(pay(depositor, otherLoanKeylet.key, asset(otherPrincipal).value(), tfLoanLatePayment));
        env.close();

        auto const loanSleAfter = env.le(otherLoanKeylet);
        auto const vaultSleAfter = env.le(vaultKeylet);
        if (!BEAST_EXPECT(loanSleAfter) || !BEAST_EXPECT(vaultSleAfter))
            return;
        Number const principalPaid =
            principalBefore - Number(loanSleAfter->at(sfPrincipalOutstanding));
        auto const after = snapshotVault(env, vaultKeylet, asset);

        // The full off-grid amount transfers because AssetsAvailable's grid is finer
        // than AssetsTotal's cache grid.
        BEAST_EXPECT(after.available - before.available == principalPaid);
        BEAST_EXPECT(
            principalPaid !=
            roundToAsset(asset, principalPaid, -9, Number::RoundingMode::Downward));
        BEAST_EXPECT(
            after.available - before.available == after.vaultBalance - before.vaultBalance);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultCreditKeepsAvailableGridDigit");
    }

    // Regression for a ValidVault false positive: the invariant rounded the
    // pseudo-account delta to AssetsTotal's coarser scale before the sign check,
    // so a sub-unit debit (under 5e-10) rounded to zero and failed with
    // tecINVARIANT_FAILED.
    void
    testCoarsenedVaultCreditCrossesPowerOfTen()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a credit that crosses a power of ten keeps AssetsAvailable at 16 digits");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupCoarsenIou(env);

        // crossingLoan is not yet due at the coarsening loan's ~344-day-overdue
        // mark, which leaves AssetsAvailable just under a power of ten. The
        // overpayment is computed from the observed AssetsAvailable so it crosses
        // that power of ten by construction.
        Number const crossingPrincipal{10'000};
        auto const coarsened = coarsenVault(
            env,
            owner,
            depositor,
            asset,
            {
                .extraLoans =
                    {
                        ExtraLoan{
                            .principal = crossingPrincipal,
                            .flags = tfLoanOverpayment,
                            .paymentInterval = kLongPaymentInterval,
                        },
                    },
                .overdueDays = 345,
            });
        auto const& vaultKeylet = coarsened.fixture.vaultKeylet;
        auto const& crossingLoanKeylet = coarsened.loanKeylets[1];

        auto const before = snapshotVault(env, vaultKeylet, asset);
        BEAST_EXPECT(before.available <= before.total);

        // The next power of ten above the balance: crossing it adds a digit to the
        // integer part.
        Number const nextPowerOfTen = smallestPowerOfTenAbove(before.available);
        // A margin, so the payment strictly crosses the boundary.
        Number const margin{1};
        Number const crossingPayment = nextPowerOfTen - before.available + margin;

        auto const loanSleBefore = env.le(crossingLoanKeylet);
        if (!BEAST_EXPECT(loanSleBefore))
            return;
        // The loan must hold enough principal for the crossing payment; if not,
        // grow crossingPrincipal.
        BEAST_EXPECT(crossingPayment <= Number(loanSleBefore->at(sfPrincipalOutstanding)));

        env(pay(
            depositor, crossingLoanKeylet.key, asset(crossingPayment).value(), tfLoanOverpayment));
        env.close();

        // Representable, within stored AssetsTotal, and past the boundary.
        Number const availableAfter = expectAvailableAtSixteenDigits(env, vaultKeylet, asset);
        BEAST_EXPECT(availableAfter >= nextPowerOfTen);

        checkVaultLoanSums(env, coarsened, "testCoarsenedVaultCreditCrossesPowerOfTen");
    }

    // Pay half of LoanBroker_test's former testFixedPrecisionCover minCoverBroker
    // scenario: an origination at the minimum-cover grid followed by a full
    // single payment, checked the same way LoanSet's origination half is.
    void
    testMinCoverBrokerLoanPayment()
    {
        using namespace test::jtx;
        using namespace loan_broker;

        testcase("FixedPrecision LoanBroker cover: minCoverBroker loan payment");

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const borrower{"borrower"};
        Env env{*this, features()};
        env.fund(XRP(100'000), issuer, alice, borrower);
        env.close();
        env(fset(issuer, asfAllowTrustLineClawback));
        env.close();

        PrettyAsset const iou = issuer["IOU"];
        Number const trustLimit{10, 10};
        Number const aliceFunds{10, 9};
        Number const borrowerFunds{10, 2};
        env(trust(alice, iou(trustLimit)));
        env(trust(borrower, iou(trustLimit)));
        env(pay(issuer, alice, iou(aliceFunds)));
        env(pay(issuer, borrower, iou(borrowerFunds)));

        test::jtx::Vault const vault{env};
        [[maybe_unused]] auto [createTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = alice, .asset = iou});
        std::uint8_t const vaultScale = 6;
        createTx[sfScale] = vaultScale;
        env(createTx);
        Number const vaultDeposit{100};
        env(vault.deposit(
            {.depositor = alice, .id = vaultKeylet.key, .amount = iou(vaultDeposit)}));
        vault.closePastSubscription(subscriptionDate);

        auto const minCoverBroker =
            keylet::loanBroker(alice.id(), SeqProxy::rawSequence(env.seq(alice)));
        Number const debtMaximum{100};
        std::uint32_t const coverRateMinimumPercent = 10;
        std::uint32_t const coverRateLiquidationPercent = 25;
        env(set(alice, vaultKeylet.key),
            kDebtMaximum(debtMaximum),
            kCoverRateMinimum(percentageToTenthBips(coverRateMinimumPercent)),
            kCoverRateLiquidation(percentageToTenthBips(coverRateLiquidationPercent)));
        Number const coverDepositAmount{1, -1};
        env(coverDeposit(alice, minCoverBroker.key, iou(coverDepositAmount)));
        Number const loanPrincipal{1};
        env(loan::set(borrower, minCoverBroker.key, loanPrincipal),
            Sig(sfCounterpartySignature, alice),
            Fee(env.current()->fees().base * 2));
        {
            auto const broker = env.le(minCoverBroker);
            BEAST_EXPECT(broker);
            if (broker)
                BEAST_EXPECT((broker->at(sfDebtTotal) == loanPrincipal));
        }
        test::checkFixedPrecisionVaultAssetsDeployed(
            *this,
            env,
            vaultKeylet,
            {},
            {keylet::loan(minCoverBroker.key, SeqProxy::rawSequence(1))},
            "after minCoverBroker loan origination");

        auto const loanKeylet = keylet::loan(minCoverBroker.key, SeqProxy::rawSequence(1));
        env(loan::pay(borrower, loanKeylet.key, iou(loanPrincipal).value()));
        test::checkFixedPrecisionVaultAssetsDeployed(
            *this, env, vaultKeylet, {}, {loanKeylet}, "after minCoverBroker loan payment");
    }

    // Pay half of LoanSetFixedPrecision_test::testVaultDeleteRefusedWhileDebtOutstanding:
    // once the open loan is paid off in full and removed along with its
    // debt-free broker, VaultDelete succeeds after the depositor withdraws the
    // remaining shares.
    void
    testVaultDeleteAllowedAfterLoanPayoff()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: paying a FixedPrecision loan off in full allows VaultDelete once the "
            "loan and broker are removed");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] = setupIou(env);

        Number const vaultDeposit{1'000};
        // Lends out the vault's entire deposit.
        Number const principal = vaultDeposit;
        std::uint32_t const paymentTotal = 1;
        auto const fixture = setupLendingVault(env, owner, depositor, asset, vaultDeposit);
        auto const loanKeylet = openLoan(env, fixture, principal, paymentTotal);

        test::jtx::Vault const vault{env};

        // Close the loan: one payment, zero interest.
        auto const loanSle0 = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle0))
            return;
        Number const periodicPayment = loanSle0->at(sfPeriodicPayment);
        std::int32_t const loanScale = loanSle0->at(sfLoanScale);
        Number const payoff = roundPeriodicPayment(asset, periodicPayment, loanScale);
        env(pay(depositor, loanKeylet.key, asset(payoff).value()));
        env.close();

        // LoanPay zeroes PrincipalOutstanding and PaymentRemaining on the final
        // payment but does not delete the Loan; that needs LoanDelete.
        auto const loanAfterPayoff = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanAfterPayoff))
            return;
        BEAST_EXPECT(Number(loanAfterPayoff->at(sfPrincipalOutstanding)) == beast::kZero);
        BEAST_EXPECT(loanAfterPayoff->at(sfPaymentRemaining) == 0);

        auto const brokerSle = env.le(fixture.brokerKeylet);
        if (BEAST_EXPECT(brokerSle))
            BEAST_EXPECT(Number(brokerSle->at(sfDebtTotal)) == beast::kZero);

        // The loan is closed but the vault still holds cash and the depositor its
        // shares, so VaultDelete is still refused.
        env(vault.del({.owner = owner, .id = fixture.vaultKeylet.key}), Ter(tecHAS_OBLIGATIONS));
        env.close();

        // Delete the closed Loan and the debt-free LoanBroker; they would otherwise
        // keep the pseudo-account non-empty.
        env(loan::del(depositor, loanKeylet.key));
        env.close();
        env(loan_broker::del(owner, fixture.brokerKeylet.key));
        env.close();

        // Past the Investment phase the depositor redeems every share, then delete
        // succeeds.
        env.close(fixture.redemptionDate + std::chrono::seconds{1});
        auto const vaultSleFull = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSleFull))
            return;
        Number const remaining = vaultSleFull->at(sfAssetsAvailable);
        env(fixture.vault.withdraw(
            {.depositor = depositor, .id = fixture.vaultKeylet.key, .amount = asset(remaining)}));
        env.close();

        auto const vaultSleEmpty = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSleEmpty))
            return;
        BEAST_EXPECT(Number(vaultSleEmpty->at(sfAssetsAvailable)) == beast::kZero);

        env(vault.del({.owner = owner, .id = fixture.vaultKeylet.key}), Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(!env.le(fixture.vaultKeylet));
    }

    // Rejects origination on a Vault that is already coarsened (its stored
    // scale differs from its base scale), independent of this loan's own
    // interest. This exercises the "already coarsened" guard specifically:
    // the loan requested here carries zero interest, so the Open-zone
    // capacity check would pass trivially, and only the coarsened-vault
    // check can be the reason for the rejection.
    void
    testOriginationRejectedOnAlreadyCoarsenedVault()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("LoanSet rejects origination on an already-coarsened FixedPrecision vault");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] =
            setupIou(env, {.depositorTrust = 30'000'000, .depositorFunds = 10'000'000});

        Number const depositAmount{899'999};
        // A 15-year investment window, as in LoanPayFixedPrecisionBase::coarsenVault.
        std::chrono::seconds const investmentWindow{15 * 365 * 24 * 60 * 60};
        std::uint8_t const scale = 10;
        auto const fixture =
            setupLendingVault(env, owner, depositor, asset, depositAmount, investmentWindow, scale);

        // Originate one loan with the maximum late-interest rate, then let it
        // go overdue long enough that a late payment coarsens the Vault
        // (pushes getVaultScale() away from getVaultBaseScale()).
        std::uint32_t const gracePeriod = 60;
        std::uint32_t const paymentInterval = 24 * 60 * 60;
        Number const loanPrincipal{700'000};
        std::uint32_t const paymentTotal = 5;
        auto const coarseningLoanKeylet =
            keylet::loan(fixture.brokerKeylet.key, SeqProxy::rawSequence(1));
        env(set(depositor, fixture.brokerKeylet.key, loanPrincipal),
            kInterestRate(TenthBips32(0)),
            kLateInterestRate(lending::kMaxLateInterestRate),
            kGracePeriod(gracePeriod),
            kPaymentInterval(paymentInterval),
            kPaymentTotal(paymentTotal),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const loanSle = env.le(coarseningLoanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);

        int const overdueDays = 800;
        env.close(
            NetClock::time_point{NetClock::duration{dueDate + gracePeriod}} +
            std::chrono::seconds{overdueDays * 24 * 60 * 60});

        // Generously covers the coarsening loan's principal plus accrued late
        // interest.
        Number const latePaymentAmount = loanPrincipal * 10;
        env(
            pay(depositor,
                coarseningLoanKeylet.key,
                asset(latePaymentAmount).value(),
                tfLoanLatePayment));
        env.close();

        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        // The precondition for this test: the Vault is now coarsened.
        BEAST_EXPECT(getVaultScale(vaultSle) != getVaultBaseScale(vaultSle));

        // Zero interest: the Open-zone capacity check alone would pass. Only
        // the "already coarsened" check can produce the rejection.
        Number const minimalPrincipal{1};
        std::uint32_t const singlePaymentTotal = 1;
        env(set(depositor, fixture.brokerKeylet.key, minimalPrincipal),
            kInterestRate(TenthBips32(0)),
            kGracePeriod(gracePeriod),
            kPaymentInterval(paymentInterval),
            kPaymentTotal(singlePaymentTotal),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2),
            Ter(tecLIMIT_EXCEEDED));
        env.close();

        checkVaultLoanSums(env, fixture, {coarseningLoanKeylet}, "already-coarsened rejection");
    }

    // The next tests try to originate a loan whose interest would coarsen a
    // FixedPrecision vault. The LoanSet Open-zone guard rejects it before that
    // happens, so each asserts the rejection.

    // A 100%-interest, single one-year-payment loan of principal would
    // recognize about its principal again as interest, which the Open-zone guard
    // rejects: the vault stays at its base scale with no debt.
    // The borrower's and the owner's trust lines round the same fee to 16 digits
    // independently, ties to even, so the debit and the credit can differ by a
    // unit. The payment still succeeds.
    void
    testFeeLegRoundsUnequally()
    {
        using namespace test::jtx;
        using namespace loan;

        struct Row
        {
            char const* name = nullptr;
            Number principal{0};
            std::uint32_t paymentTotal = 0;
            Number fee{0};
            bool ownerIsBorrower = false;
            // Zero leaves that balance as set up.
            Number ownerTarget{0};
            Number borrowerTarget{0};
            Number ownerChange{0};
        };
        // 1.5 units of the 1e6 balances' last digit: the borrower's debit rounds
        // to 1e-9 and the owner's credit to 2e-9.
        Number const splitFee{15, -10};
        Number const borrowerTarget{1'000'000'000'000'003LL, -9};
        Number const ownerTarget{1'000'000'000'000'004LL, -9};
        Row const rows[] = {
            {
                .name = "Lending: a terminal fee that rounds differently on the borrower's and "
                        "the owner's trust lines",
                .principal = Number{9, -10},
                .paymentTotal = 1,
                .fee = splitFee,
                .ownerTarget = ownerTarget,
                .borrowerTarget = borrowerTarget,
                .ownerChange = Number{2, -9},
            },
            {
                .name = "Lending: a non-terminal fee that rounds differently on the borrower's "
                        "and the owner's trust lines",
                .principal = Number{2, -9},
                .paymentTotal = 2,
                .fee = splitFee,
                .ownerTarget = ownerTarget,
                .borrowerTarget = borrowerTarget,
                .ownerChange = Number{2, -9},
            },
            // The owner pays the fee to itself, so it does not move, and the
            // 1e-9 vault credit rounds away on the owner's 2e7 balance.
            {
                .name = "Lending: a vault credit that rounds away on an owner-borrower's trust "
                        "line with a self-paid fee",
                .principal = Number{2, -9},
                .paymentTotal = 2,
                .fee = Number{1},
                .ownerIsBorrower = true,
                .ownerTarget = Number{20'000'000},
                .ownerChange = Number{0},
            },
        };
        for (auto const& row : rows)
        {
            testcase(row.name);

            Env env(*this, features());
            auto const accounts = setupCoarsenIou(env);
            auto const& [issuer, owner, depositor, asset] = accounts;
            Account const dustBorrower{"dustBorrower"};
            fundIouHolder(env, dustBorrower, accounts, kDustBorrowerTrustLimit, kDustBorrowerFunds);
            Account const& borrower = row.ownerIsBorrower ? owner : dustBorrower;
            Number const fee = row.fee;

            auto const coarsened = coarsenVault(
                env,
                owner,
                depositor,
                asset,
                {
                    .extraLoans =
                        {
                            ExtraLoan{
                                .principal = row.principal,
                                .paymentTotal = row.paymentTotal,
                                .paymentInterval = kLongPaymentInterval,
                                .borrower = borrower,
                                .serviceFee = fee,
                            },
                        },
                });
            auto const& loanKeylet = coarsened.loanKeylets[1];

            for (auto const& [holder, target] :
                 {std::pair{&owner, row.ownerTarget}, std::pair{&dustBorrower, row.borrowerTarget}})
            {
                if (target == beast::kZero)
                    continue;
                env(trust(*holder, asset(target * 2)));
                env.close();
                Number const current = env.balance(*holder, asset).value();
                env(test::jtx::pay(issuer, *holder, asset(target - current)));
                env.close();
                BEAST_EXPECT(env.balance(*holder, asset).value() == target);
            }

            auto const loanBefore = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanBefore))
                return;
            Number const periodic = loanBefore->at(sfPeriodicPayment);
            std::uint32_t const remainingBefore = loanBefore->at(sfPaymentRemaining);
            Number const ownerBefore = env.balance(owner, asset).value();

            env(pay(borrower, loanKeylet.key, asset(periodic + fee).value()));
            env.close();

            auto const loanAfter = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanAfter))
                return;
            BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == remainingBefore - 1);
            BEAST_EXPECT(env.balance(owner, asset).value() - ownerBefore == row.ownerChange);

            checkVaultLoanSums(env, coarsened, row.name);
        }
    }

    // The same unequal rounding on a CashBasis Vault.
    void
    testFeeLegRoundsUnequallyCashBasis()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a CashBasis fee that rounds differently on the borrower's and the owner's "
            "trust lines");

        Env env(*this, withoutFixedPrecision(features()));
        auto const accounts = setupCoarsenIou(env);
        auto const& [issuer, owner, depositor, asset] = accounts;
        Account const borrower{"dustBorrower"};
        fundIouHolder(env, borrower, accounts, Number{3'000'000}, Number{2});

        // Below 1e6 the loan scale is -10, so LoanSet accepts the 1.5e-9 fee. A
        // second loan's interest then takes the Vault past 1e6, so every balance
        // in the payment ends on the -9 exponent.
        std::chrono::seconds const window{15 * 365 * 24 * 60 * 60};
        auto const fixture =
            setupLendingVault(env, owner, depositor, asset, Number{999'000}, window);
        enableFixAfterCreate(env, features(), fixture.vaultKeylet);
        auto const brokerSle = env.le(fixture.brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        std::uint32_t const loanSequence = brokerSle->at(sfLoanSequence);
        auto const loanKeylet =
            keylet::loan(fixture.brokerKeylet.key, SeqProxy::rawSequence(loanSequence));
        auto const growKeylet =
            keylet::loan(fixture.brokerKeylet.key, SeqProxy::rawSequence(loanSequence + 1));
        std::uint32_t const year = 365 * 24 * 60 * 60;
        Number const fee{15, -10};
        env(set(borrower, fixture.brokerKeylet.key, Number{1}),
            kInterestRate(TenthBips32(0)),
            kPaymentInterval(year),
            kPaymentTotal(1),
            kLoanServiceFee(fee),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        env(set(depositor, fixture.brokerKeylet.key, Number{10'000}),
            kInterestRate(percentageToTenthBips(100)),
            kPaymentInterval(year),
            kPaymentTotal(1),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        auto const growLoan = env.le(growKeylet);
        if (!BEAST_EXPECT(growLoan && env.le(loanKeylet)))
            return;
        env(pay(depositor, growKeylet.key, asset(Number(growLoan->at(sfPeriodicPayment))).value()));
        env.close();

        for (auto const& [holder, target] : {
                 std::pair{&owner, Number{1'000'000'000'000'004LL, -9}},
                 std::pair{&borrower, Number{2'000'000'000'000'003LL, -9}},
             })
        {
            env(trust(*holder, asset(Number{3'000'000})));
            env.close();
            Number const current = env.balance(*holder, asset).value();
            env(test::jtx::pay(issuer, *holder, asset(target - current)));
            env.close();
            BEAST_EXPECT(env.balance(*holder, asset).value() == target);
        }
        auto const vaultSle = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(getVaultVersion(vaultSle) == VaultVersion::CashBasis);
        Number const ownerBefore = env.balance(owner, asset).value();

        env(pay(borrower, loanKeylet.key, asset(Number{1} + fee).value()));
        env.close();

        auto const loanAfter = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanAfter))
            return;
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(env.balance(owner, asset).value() - ownerBefore == Number(2, -9));
    }

    // The loans of the late payment tests have a payment due every 120 seconds.
    static constexpr std::uint32_t kLatePaymentInterval = 120;

    struct ImpairedLoanParams
    {
        AssetKind kind = AssetKind::Iou;
        // Due dates that pass without a payment before the loans are impaired.
        std::uint32_t missedDueDates = 1;
        // Opens a second loan of this amount, which is impaired as well and is never paid.
        std::optional<Number> unpaidLoanPrincipal = std::nullopt;
        std::uint32_t paymentTotal = 5;
        std::uint32_t paymentInterval = kLatePaymentInterval;
        // What the borrower offers for one instalment. LoanPay takes only what is due.
        Number instalment{200};
        TenthBips32 interestRate = TenthBips32(0);
        // The yearly penalty rate on overdue principal, which the vault receives.
        std::optional<TenthBips32> lateInterestRate = std::nullopt;
        // A flat fee to the broker owner on each late payment.
        std::optional<Number> latePaymentFee = std::nullopt;
        TenthBips16 managementFeeRate = TenthBips16(0);
        std::uint32_t loanFlags = 0;
        // Lets the issuer claw the asset back from the vault.
        bool clawback = false;
        // First-Loss Capital: the broker's cover rates and what its owner deposits as cover.
        TenthBips32 coverRateMinimum = TenthBips32(0);
        TenthBips32 coverRateLiquidation = TenthBips32(0);
        Number coverDeposit{0};
    };

    struct ImpairedLoan
    {
        AssetAccounts accounts;
        LendingFixture fixture;
        // The loan that the tests pay late.
        Keylet loanKeylet;
        STAmount instalment;
        // Loans in the same vault that are impaired with it and are never paid.
        std::vector<Keylet> unpaidLoanKeylets;
    };

    // What the late payment tests check once the borrower has paid.
    struct LoanLossState
    {
        bool loanImpaired = false;
        bool loanDefaulted = false;
        std::uint32_t paymentRemaining = 0;
        std::uint32_t nextPaymentDueDate = 0;
        Number loanPrincipal{0};
        Number vaultLoss{0};
        Number vaultAssetsDeployed{0};
        Number vaultAssetsTotal{0};
        VaultVersion vaultVersion = VaultVersion::Legacy;
        Number brokerCover{0};
    };

    // Opens a loan of 1,000 on a new vault of 10,000. By default the loan is at 0% in five
    // payments of 200, one every 120 seconds. It lets missedDueDates due dates pass without a
    // payment, and then impairs every loan it opened. The vault must be FixedPrecision.
    ImpairedLoan
    setupImpairedLoan(test::jtx::Env& env, ImpairedLoanParams const& params)
    {
        static constexpr std::uint32_t kGraceSeconds = 60;

        auto const accounts = setupAssetAccounts(env, params.kind, {.clawback = params.clawback});
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            Number{10'000},
            std::chrono::seconds{1'000'000},
            std::nullopt,
            params.coverRateMinimum,
            params.coverRateLiquidation,
            params.managementFeeRate);
        expectFixedPrecisionVault(env, fixture);

        if (params.coverDeposit != beast::kZero)
        {
            // The depositor holds all of an IOU or an MPT, so it hands the cover to the owner.
            STAmount const cover{accounts.asset.raw(), params.coverDeposit};
            env(test::jtx::pay(accounts.depositor, accounts.owner, cover));
            env.close();
            env(test::jtx::loan_broker::coverDeposit(
                accounts.owner, fixture.brokerKeylet.key, cover));
            env.close();
        }

        std::vector<Keylet> loanKeylets{
            openLoan(
                env,
                fixture,
                Number{1'000},
                params.paymentTotal,
                {
                    .interestRate = params.interestRate,
                    .flags = params.loanFlags,
                    .paymentInterval = params.paymentInterval,
                    .gracePeriod = kGraceSeconds,
                    .lateInterestRate = params.lateInterestRate,
                    .latePaymentFee = params.latePaymentFee,
                }),
        };
        if (params.unpaidLoanPrincipal)
        {
            loanKeylets.push_back(openLoan(
                env,
                fixture,
                *params.unpaidLoanPrincipal,
                5,
                {.paymentInterval = kLatePaymentInterval, .gracePeriod = kGraceSeconds}));
        }

        impairAfterMissedDueDates(env, fixture, loanKeylets, params.missedDueDates);

        return ImpairedLoan{
            .accounts = accounts,
            .fixture = fixture,
            .loanKeylet = loanKeylets.front(),
            .instalment = STAmount{accounts.asset.raw(), params.instalment},
            .unpaidLoanKeylets = std::vector<Keylet>(loanKeylets.begin() + 1, loanKeylets.end()),
        };
    }

    // Pays count instalments of the loan late, each in its own ledger.
    static void
    payLateInstalments(test::jtx::Env& env, ImpairedLoan const& impaired, std::uint32_t count = 1)
    {
        using namespace test::jtx;
        using namespace loan;

        for (std::uint32_t paid = 0; paid < count; ++paid)
        {
            env(
                pay(impaired.fixture.depositor,
                    impaired.loanKeylet.key,
                    impaired.instalment,
                    tfLoanLatePayment));
            env.close();
        }
    }

    // Reads the paid loan, the paper loss of its vault and the cover of its broker. Fails the
    // test if one of these ledger entries is missing.
    LoanLossState
    readLoanLossState(test::jtx::Env& env, ImpairedLoan const& impaired)
    {
        auto const loanSle = env.le(impaired.loanKeylet);
        auto const vaultSle = env.le(impaired.fixture.vaultKeylet);
        auto const brokerSle = env.le(impaired.fixture.brokerKeylet);
        if (!BEAST_EXPECT(loanSle && vaultSle && brokerSle))
            return {};
        return {
            .loanImpaired = loanSle->isFlag(lsfLoanImpaired),
            .loanDefaulted = loanSle->isFlag(lsfLoanDefault),
            .paymentRemaining = loanSle->at(sfPaymentRemaining),
            .nextPaymentDueDate = loanSle->at(sfNextPaymentDueDate),
            .loanPrincipal = loanSle->at(sfPrincipalOutstanding),
            .vaultLoss = vaultSle->at(sfLossUnrealized),
            .vaultAssetsDeployed = vaultSle->at(sfAssetsDeployed),
            .vaultAssetsTotal = getAssetsTotal(vaultSle),
            .vaultVersion = getVaultVersion(vaultSle),
            .brokerCover = brokerSle->at(sfCoverAvailable),
        };
    }

    // What expectLoanLossSteps expects of the loan and its vault after one step of a test.
    struct LoanLossStep
    {
        bool loanImpaired = false;
        std::uint32_t paymentRemaining = 0;
        Number vaultLoss{0};
    };

    // Checks the impairment, the payments left and the paper loss after each step of a test.
    void
    expectLoanLossSteps(
        std::vector<LoanLossState> const& states,
        std::vector<LoanLossStep> const& expected)
    {
        if (!BEAST_EXPECT(states.size() == expected.size()))
            return;
        for (std::size_t step = 0; step < expected.size(); ++step)
        {
            std::string const label = "step " + std::to_string(step + 1);
            BEAST_EXPECTS(states[step].loanImpaired == expected[step].loanImpaired, label);
            BEAST_EXPECTS(states[step].paymentRemaining == expected[step].paymentRemaining, label);
            BEAST_EXPECTS(states[step].vaultLoss == expected[step].vaultLoss, label);
        }
    }

    // A borrower three instalments behind pays one instalment. Two instalments are
    // still overdue, so the loan stays impaired and the vault keeps a paper loss for the
    // principal that is still owed.
    void
    testLatePaymentKeepsLateLoanImpaired(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment keeps a loan impaired while it is still late, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 3});

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.vaultLoss == Number{800});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A borrower one instalment behind pays that instalment. The loan is up to date again,
    // so the payment clears the impairment and the paper loss.
    void
    testLatePaymentUnimpairsLoanBroughtUpToDate(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment unimpairs a loan it brings up to date, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 1});

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // Without fixLendingProtocolV1_2 a late payment clears the impairment and the whole paper loss
    // even though the loan is still late. The vault is created with the amendment on, which
    // makes it FixedPrecision, and the amendment is switched off before the payment.
    void
    testLatePaymentUnimpairsLateLoanWithoutFix(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment unimpairs a late loan without fixLendingProtocolV1_2, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 3});
        env.disableFeature(fixLendingProtocolV1_2);
        env.close();

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.vaultVersion == VaultVersion::FixedPrecision);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{800});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // On a CashBasis vault created before fixLendingProtocolV1_2, a late payment still clears the
    // impairment and the whole paper loss while the loan is late, as in 3.5.0. The broker can
    // not unimpair the late loan.
    void
    testLatePaymentUnimpairsLateLoanOnCashBasis(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a late payment unimpairs a late loan on a CashBasis vault, " +
            getAssetKindName(kind));

        Env env(*this, withoutFixedPrecision(features()));
        auto const accounts = setupAssetAccounts(env, kind);
        auto const fixture = setupLendingVault(
            env, accounts.owner, accounts.depositor, accounts.asset, Number{10'000});
        enableFixAfterCreate(env, features(), fixture.vaultKeylet);

        // A loan of 1,000 at 0% in five payments of 200, three instalments behind.
        Keylet const loanKeylet = openLoan(
            env,
            fixture,
            Number{1'000},
            5,
            {.paymentInterval = kLatePaymentInterval, .gracePeriod = 60});
        impairAfterMissedDueDates(env, fixture, {loanKeylet}, 3);
        ImpairedLoan const impaired{
            .accounts = accounts,
            .fixture = fixture,
            .loanKeylet = loanKeylet,
            .instalment = STAmount{accounts.asset.raw(), Number{200}},
            .unpaidLoanKeylets = {},
        };

        env(manage(fixture.owner, loanKeylet.key, tfLoanUnimpair), Ter(tecNO_PERMISSION));
        env.close();
        BEAST_EXPECT(readLoanLossState(env, impaired).loanImpaired);

        env(pay(fixture.depositor, loanKeylet.key, impaired.instalment, tfLoanLatePayment),
            Ter(tesSUCCESS));
        env.close();

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.vaultVersion == VaultVersion::CashBasis);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        auto const loanSle = env.le(loanKeylet);
        BEAST_EXPECT(loanSle && isPaymentLate(*env.current(), loanSle));
        BEAST_EXPECT(state.vaultLoss == Number{0});
    }

    // A borrower three instalments behind pays one, so the loan stays impaired with a paper loss
    // of 800. The grace period of the next instalment has ended, so the broker defaults the loan.
    // The 800 comes off the paper loss, off AssetsDeployed and off the vault's total of 10,000.
    void
    testDefaultClearsLossKeptByLatePayment(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a default clears the paper loss that a late payment kept, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 3});
        payLateInstalments(env, impaired);

        env(manage(impaired.fixture.owner, impaired.loanKeylet.key, tfLoanDefault));
        env.close();

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.loanDefaulted);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{0});
        BEAST_EXPECT(state.vaultAssetsTotal == Number{9'200});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // The broker holds a cover of 100 at a minimum rate of 10%, and a default may use half of
    // the minimum. A borrower three instalments behind pays one and is defaulted with 800 owed.
    //
    // The minimum cover for 800 is 80, so the cover pays 40. The vault writes off the other 760
    // of its 10,000, and no paper loss is left.
    void
    testDefaultWithCoverClearsLossKeptByLatePayment(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a default with cover clears the paper loss that a late payment kept, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(
            env,
            {
                .kind = kind,
                .missedDueDates = 3,
                .coverRateMinimum = percentageToTenthBips(10),
                .coverRateLiquidation = percentageToTenthBips(50),
                .coverDeposit = Number{100},
            });
        payLateInstalments(env, impaired);

        env(manage(impaired.fixture.owner, impaired.loanKeylet.key, tfLoanDefault));
        env.close();

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.loanDefaulted);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{0});
        BEAST_EXPECT(state.vaultAssetsTotal == Number{9'240});
        BEAST_EXPECT(state.brokerCover == Number{60});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // Two impaired loans of 1,000 and 500 are both three instalments behind, and one instalment
    // of the first is paid. Both stay impaired, and the paper loss drops by the 200 paid to 1,300.
    void
    testLatePaymentKeepsLossOfTwoLateLoans(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment keeps the paper loss of two loans that are still late, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(
            env, {.kind = kind, .missedDueDates = 3, .unpaidLoanPrincipal = Number{500}});
        Keylet const unpaidLoanKeylet = impaired.unpaidLoanKeylets.front();

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        auto const unpaidLoanSle = env.le(unpaidLoanKeylet);
        BEAST_EXPECT(state.loanImpaired);
        BEAST_EXPECT(unpaidLoanSle && unpaidLoanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(state.vaultLoss == Number{1'300});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet, unpaidLoanKeylet});
    }

    // Two impaired loans of 1,000 and 500 are each one instalment behind. Paying the late
    // instalment of the first unimpairs only that loan, and the vault keeps the 500 paper loss.
    void
    testLatePaymentKeepsLossOfOtherImpairedLoan(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment keeps the paper loss of another impaired loan, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(
            env, {.kind = kind, .missedDueDates = 1, .unpaidLoanPrincipal = Number{500}});
        Keylet const unpaidLoanKeylet = impaired.unpaidLoanKeylets.front();

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        auto const unpaidLoanSle = env.le(unpaidLoanKeylet);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(unpaidLoanSle && unpaidLoanSle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(state.vaultLoss == Number{500});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet, unpaidLoanKeylet});
    }

    // A loan with a single instalment is impaired and then paid late. That payment is also the
    // last one, so it unimpairs the loan and clears the paper loss.
    void
    testLatePaymentUnimpairsSingleInstalmentLoan(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment unimpairs a loan with a single instalment, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(
            env,
            {.kind = kind, .missedDueDates = 1, .paymentTotal = 1, .instalment = Number{1'000}});

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 0);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{0});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A borrower who missed every due date pays the five instalments late, one at a time. Each
    // payment takes the 200 it repays off the paper loss, and the loan stays impaired until the
    // last one pays it off. The vault then has its 10,000 back and nothing out on loan.
    void
    testLatePaymentsPayOffOneByOne(AssetKind kind)
    {
        using namespace test::jtx;

        testcase("Lending: late payments pay a loan off one at a time, " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 5});
        std::vector<LoanLossState> states;

        for (std::uint32_t paid = 0; paid < 5; ++paid)
        {
            payLateInstalments(env, impaired);
            states.push_back(readLoanLossState(env, impaired));
        }

        expectLoanLossSteps(
            states,
            {
                {.loanImpaired = true, .paymentRemaining = 4, .vaultLoss = Number{800}},
                {.loanImpaired = true, .paymentRemaining = 3, .vaultLoss = Number{600}},
                {.loanImpaired = true, .paymentRemaining = 2, .vaultLoss = Number{400}},
                {.loanImpaired = true, .paymentRemaining = 1, .vaultLoss = Number{200}},
                {.loanImpaired = false, .paymentRemaining = 0, .vaultLoss = Number{0}},
            });
        BEAST_EXPECT(states.back().vaultAssetsDeployed == Number{0});
        BEAST_EXPECT(states.back().vaultAssetsTotal == Number{10'000});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A borrower three instalments behind pays them late, one at a time. The first two leave the
    // loan late and impaired. The third brings it up to date with two payments left, which
    // unimpairs it and clears the paper loss.
    void
    testLatePaymentsCatchUpOneByOne(AssetKind kind)
    {
        using namespace test::jtx;

        testcase("Lending: late payments catch a loan up one at a time, " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 3});
        std::vector<LoanLossState> states;

        for (std::uint32_t paid = 0; paid < 3; ++paid)
        {
            payLateInstalments(env, impaired);
            states.push_back(readLoanLossState(env, impaired));
        }

        expectLoanLossSteps(
            states,
            {
                {.loanImpaired = true, .paymentRemaining = 4, .vaultLoss = Number{800}},
                {.loanImpaired = true, .paymentRemaining = 3, .vaultLoss = Number{600}},
                {.loanImpaired = false, .paymentRemaining = 2, .vaultLoss = Number{0}},
            });
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // Closes a ledger secondsPastDue after the due date that follows the loan's next one.
    // Returns the time at which the next transaction is applied.
    std::uint32_t
    closeLedgerPastSecondDueDate(
        test::jtx::Env& env,
        ImpairedLoan const& impaired,
        std::uint32_t secondsPastDue)
    {
        std::uint32_t const secondDueDate =
            env.le(impaired.loanKeylet)->at(sfNextPaymentDueDate) + kLatePaymentInterval;
        closeToTime(env, Tp{D{secondDueDate + secondsPastDue}});
        return env.current()->parentCloseTime().time_since_epoch().count();
    }

    // A borrower one instalment behind pays it at the very second the next instalment falls
    // due. A payment is only late after its due date, so the loan is up to date and unimpaired.
    void
    testLatePaymentUnimpairsLoanDueNow(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment unimpairs a loan whose next payment is due now, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 1});
        std::uint32_t const paymentTime = closeLedgerPastSecondDueDate(env, impaired, 0);

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.nextPaymentDueDate == paymentTime);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // The same payment made 10 seconds later, which is one step of the close time grid. The
    // next instalment is now overdue, so the loan stays impaired with a paper loss of 800.
    void
    testLatePaymentKeepsLoanImpairedJustPastDue(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment keeps a loan impaired just past its next due date, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 1});
        std::uint32_t const paymentTime = closeLedgerPastSecondDueDate(env, impaired, 10);

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.nextPaymentDueDate + 10 == paymentTime);
        BEAST_EXPECT(state.loanImpaired);
        BEAST_EXPECT(state.vaultLoss == Number{800});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A borrower three instalments behind pays one, so the loan is still late and impaired with
    // four payments left. It rejects each transaction below, and the rejected transaction
    // leaves the loan and the vault as they were.
    void
    testStillLateLoanRejects(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        enum class TxKind { Manage, Pay, Delete };
        struct Case
        {
            char const* name = nullptr;
            TxKind txKind = TxKind::Manage;
            std::uint32_t flags = 0;
            // What a LoanPay offers.
            Number payment{0};
            TER expected = tesSUCCESS;
            std::uint32_t loanFlags = 0;
            // The borrower is one instalment behind instead, and pays it 10 seconds after the
            // next one fell due. That next instalment is inside its grace period of 60 seconds.
            bool inGracePeriod = false;
        };
        Case const cases[] = {
            // The broker can neither impair the loan again nor unimpair it.
            {
                .name = "LoanManage with tfLoanImpair",
                .txKind = TxKind::Manage,
                .flags = tfLoanImpair,
                .expected = tecNO_PERMISSION,
            },
            {
                .name = "LoanManage with tfLoanUnimpair",
                .txKind = TxKind::Manage,
                .flags = tfLoanUnimpair,
                .expected = tecNO_PERMISSION,
            },
            // The loan allows overpayments, but any payment without tfLoanLatePayment is
            // rejected, even one of 900 that covers all that is owed.
            {
                .name = "LoanPay with no flag",
                .txKind = TxKind::Pay,
                .flags = 0,
                .payment = Number{900},
                .expected = tecEXPIRED,
                .loanFlags = tfLoanOverpayment,
            },
            {
                .name = "LoanPay with tfLoanFullPayment",
                .txKind = TxKind::Pay,
                .flags = tfLoanFullPayment,
                .payment = Number{900},
                .expected = tecEXPIRED,
                .loanFlags = tfLoanOverpayment,
            },
            {
                .name = "LoanPay with tfLoanOverpayment",
                .txKind = TxKind::Pay,
                .flags = tfLoanOverpayment,
                .payment = Number{900},
                .expected = tecEXPIRED,
                .loanFlags = tfLoanOverpayment,
            },
            // A second late payment offers 199, which is under the 200 that is due.
            {
                .name = "a late payment that is too small",
                .txKind = TxKind::Pay,
                .flags = tfLoanLatePayment,
                .payment = Number{199},
                .expected = tecINSUFFICIENT_PAYMENT,
            },
            // The broker can not default the loan before the grace period ends.
            {
                .name = "a default inside the grace period",
                .txKind = TxKind::Manage,
                .flags = tfLoanDefault,
                .expected = tecTOO_SOON,
                .inGracePeriod = true,
            },
            // The broker can not delete a loan that has payments left.
            {
                .name = "LoanDelete",
                .txKind = TxKind::Delete,
                .expected = tecHAS_OBLIGATIONS,
            },
        };
        for (Case const& c : cases)
        {
            testcase(
                std::string{"Lending: a loan that is still late rejects "} + c.name + ", " +
                getAssetKindName(kind));

            Env env(*this, features());
            std::uint32_t const missedDueDates = c.inGracePeriod ? 1 : 3;
            auto const impaired = setupImpairedLoan(
                env, {.kind = kind, .missedDueDates = missedDueDates, .loanFlags = c.loanFlags});
            if (c.inGracePeriod)
                closeLedgerPastSecondDueDate(env, impaired, 10);
            payLateInstalments(env, impaired);
            json::Value tx;
            switch (c.txKind)
            {
                case TxKind::Manage:
                    tx = manage(impaired.fixture.owner, impaired.loanKeylet.key, c.flags);
                    break;
                case TxKind::Pay:
                    tx =
                        pay(impaired.fixture.depositor,
                            impaired.loanKeylet.key,
                            STAmount{impaired.accounts.asset.raw(), c.payment},
                            c.flags);
                    break;
                case TxKind::Delete:
                    tx = loan::del(impaired.fixture.owner, impaired.loanKeylet.key);
                    break;
            }

            env(tx, Ter(c.expected));
            env.close();

            auto const state = readLoanLossState(env, impaired);
            BEAST_EXPECT(state.loanImpaired);
            BEAST_EXPECT(!state.loanDefaulted);
            BEAST_EXPECT(state.paymentRemaining == 4);
            BEAST_EXPECT(state.vaultLoss == Number{800});
            BEAST_EXPECT(state.vaultAssetsDeployed == Number{800});
            BEAST_EXPECT(state.vaultAssetsTotal == Number{10'000});
            checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
        }
    }

    enum class LoanEnding { PaidOff, Defaulted };

    // An impaired loan is paid off late, or is defaulted with 800 owed after one of three late
    // instalments is paid. Neither leaves a paper loss behind, so the loan, the broker and, once
    // the depositor has withdrawn what the vault holds, the vault can all be deleted.
    void
    testVaultDeletedAfterLateLoanEnds(AssetKind kind, LoanEnding ending)
    {
        using namespace test::jtx;
        using namespace loan;

        bool const defaulted = ending == LoanEnding::Defaulted;
        testcase(
            std::string{"Lending: a vault can be deleted after a late loan is "} +
            (defaulted ? "defaulted, " : "paid off, ") + getAssetKindName(kind));

        Env env(*this, features());
        std::uint32_t const missedDueDates = defaulted ? 3 : 5;
        auto const impaired =
            setupImpairedLoan(env, {.kind = kind, .missedDueDates = missedDueDates});
        auto const& fixture = impaired.fixture;
        payLateInstalments(env, impaired, defaulted ? 1 : 5);
        if (defaulted)
        {
            env(manage(fixture.owner, impaired.loanKeylet.key, tfLoanDefault));
            env.close();
        }
        // The default writes the 800 off, which leaves 9,200 of the 10,000 deposited.
        STAmount const vaultAssets{
            impaired.accounts.asset.raw(), Number{defaulted ? 9'200 : 10'000}};

        env(loan::del(fixture.owner, impaired.loanKeylet.key));
        env.close();
        env(loan_broker::del(fixture.owner, fixture.brokerKeylet.key));
        env.close();
        env.close(fixture.redemptionDate + std::chrono::seconds{1});
        env(fixture.vault.withdraw({
            .depositor = fixture.depositor,
            .id = fixture.vaultKeylet.key,
            .amount = vaultAssets,
        }));
        env.close();
        env(fixture.vault.del({.owner = fixture.owner, .id = fixture.vaultKeylet.key}));
        env.close();

        BEAST_EXPECT(!env.le(impaired.loanKeylet));
        BEAST_EXPECT(!env.le(fixture.brokerKeylet));
        BEAST_EXPECT(!env.le(fixture.vaultKeylet));
    }

    // A loan goes late and is impaired three times over its life. A late payment that leaves it
    // late keeps the impairment, one that catches up clears it, and each new impairment books
    // the principal that is still owed at that time.
    void
    testLoanImpairedAndCaughtUpRepeatedly(AssetKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: a loan is impaired and catches up several times, " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedLoan(env, {.kind = kind, .missedDueDates = 2});
        std::vector<LoanLossState> states;

        // Two instalments behind: the first late payment leaves the loan late.
        payLateInstalments(env, impaired);
        states.push_back(readLoanLossState(env, impaired));
        // The second late payment brings the loan up to date.
        payLateInstalments(env, impaired);
        states.push_back(readLoanLossState(env, impaired));
        // The third instalment is paid on time. The fourth goes late and the loan is impaired.
        env(pay(impaired.fixture.depositor, impaired.loanKeylet.key, impaired.instalment));
        env.close();
        impairAfterMissedDueDates(env, impaired.fixture, {impaired.loanKeylet}, 1);
        states.push_back(readLoanLossState(env, impaired));
        // The fourth instalment is paid late, which brings the loan up to date again.
        payLateInstalments(env, impaired);
        states.push_back(readLoanLossState(env, impaired));
        // The last instalment goes late and the loan is impaired a third time.
        impairAfterMissedDueDates(env, impaired.fixture, {impaired.loanKeylet}, 1);
        states.push_back(readLoanLossState(env, impaired));
        // The last instalment is paid late, which pays the loan off.
        payLateInstalments(env, impaired);
        states.push_back(readLoanLossState(env, impaired));

        expectLoanLossSteps(
            states,
            {
                {.loanImpaired = true, .paymentRemaining = 4, .vaultLoss = Number{800}},
                {.loanImpaired = false, .paymentRemaining = 3, .vaultLoss = Number{0}},
                {.loanImpaired = true, .paymentRemaining = 2, .vaultLoss = Number{400}},
                {.loanImpaired = false, .paymentRemaining = 1, .vaultLoss = Number{0}},
                {.loanImpaired = true, .paymentRemaining = 1, .vaultLoss = Number{200}},
                {.loanImpaired = false, .paymentRemaining = 0, .vaultLoss = Number{0}},
            });
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    static std::string
    getVaultOperationName(Debit operation)
    {
        return operation == Debit::Withdraw ? "VaultWithdraw" : "VaultClawback";
    }

    // A borrower three instalments behind pays one, so the vault keeps a paper loss of 800. The
    // vault then passes its redemption date, which is when VaultWithdraw becomes possible.
    ImpairedLoan
    setupStillLateLoanInRedemption(test::jtx::Env& env, AssetKind kind)
    {
        auto const impaired =
            setupImpairedLoan(env, {.kind = kind, .missedDueDates = 3, .clawback = true});
        payLateInstalments(env, impaired);
        env.close(impaired.fixture.redemptionDate + std::chrono::seconds{1});
        return impaired;
    }

    // The depositor withdraws 1,000 from the loan's vault, or the issuer claws 500 back from it.
    void
    submitVaultOperation(test::jtx::Env& env, ImpairedLoan const& impaired, Debit operation)
    {
        debitAvailable(
            env,
            impaired.fixture,
            operation,
            impaired.accounts.issuer,
            impaired.fixture.depositor,
            impaired.accounts.asset,
            Number{operation == Debit::Withdraw ? 1'000 : 500});
    }

    // A vault keeps a paper loss of 800 for a loan that is still late. A withdrawal or a
    // clawback takes assets out of the vault and leaves the loan and that paper loss alone.
    void
    testVaultOperationKeepsLossOfStillLateLoan(AssetKind kind, Debit operation)
    {
        using namespace test::jtx;

        testcase(
            "Lending: " + getVaultOperationName(operation) +
            " keeps the paper loss of a loan that is still late, " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupStillLateLoanInRedemption(env, kind);

        submitVaultOperation(env, impaired, operation);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.loanImpaired);
        BEAST_EXPECT(state.vaultLoss == Number{800});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{800});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // After a withdrawal or a clawback on a vault that keeps a paper loss of 800, the borrower
    // pays the four instalments that are left. The last one unimpairs the loan and clears the
    // paper loss.
    void
    testLateLoanPaidOffAfterVaultOperation(AssetKind kind, Debit operation)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a loan that is still late is paid off after " +
            getVaultOperationName(operation) + ", " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupStillLateLoanInRedemption(env, kind);
        submitVaultOperation(env, impaired, operation);

        payLateInstalments(env, impaired, 4);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 0);
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{0});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // Impairs a loan of 1,000 at 50% interest that has an instalment every 100,000 seconds. The
    // borrower offers 202 for each instalment, which is a little more than is due.
    ImpairedLoan
    setupImpairedInterestLoan(
        test::jtx::Env& env,
        AssetKind kind,
        std::uint32_t missedDueDates,
        TenthBips16 managementFeeRate = TenthBips16(0))
    {
        return setupImpairedLoan(
            env,
            {
                .kind = kind,
                .missedDueDates = missedDueDates,
                .paymentInterval = 100'000,
                .instalment = Number{202},
                .interestRate = TenthBips32(50'000),
                .managementFeeRate = managementFeeRate,
            });
    }

    // The principal the interest loan owes after its first instalment. Part of the instalment is
    // interest, so it repays under 200: 199.366808 of an IOU, 199 of an MPT or XRP.
    static Number
    getInterestLoanPrincipalAfterOneInstalment(AssetKind kind)
    {
        return kind == AssetKind::Iou ? Number(800'633'192, -6) : Number{801};
    }

    // A loan at 50% interest is three instalments behind and the borrower pays one. The loan
    // stays impaired, and the paper loss and AssetsDeployed equal the principal owed.
    void
    testLatePaymentKeepsLossOfInterestLoan(AssetKind kind, TenthBips16 managementFeeRate)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment keeps the principal of a loan with interest as paper "
            "loss, management fee " +
            std::to_string(managementFeeRate.value()) + ", " + getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedInterestLoan(env, kind, 3, managementFeeRate);

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.loanPrincipal == getInterestLoanPrincipalAfterOneInstalment(kind));
        BEAST_EXPECT(state.vaultLoss == state.loanPrincipal);
        BEAST_EXPECT(state.vaultAssetsDeployed == state.loanPrincipal);
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A loan at 50% interest is one instalment behind and the borrower pays it, which brings the
    // loan up to date. The loan is unimpaired and no paper loss is left, while AssetsDeployed
    // still equals the principal owed.
    void
    testLatePaymentUnimpairsInterestLoanBroughtUpToDate(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment unimpairs a loan with interest it brings up to date, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedInterestLoan(env, kind, 1);

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.loanPrincipal == getInterestLoanPrincipalAfterOneInstalment(kind));
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == state.loanPrincipal);
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A loan at 50% interest misses every due date and the borrower pays the five instalments
    // late, one at a time. The last one pays the loan off, so the loan is unimpaired and the
    // vault has no paper loss and nothing out on loan.
    void
    testLastLateInstalmentUnimpairsInterestLoan(AssetKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Lending: the last instalment paid late unimpairs a loan with interest, " +
            getAssetKindName(kind));

        Env env(*this, features());
        auto const impaired = setupImpairedInterestLoan(env, kind, 5);

        payLateInstalments(env, impaired, 5);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(!state.loanImpaired);
        BEAST_EXPECT(state.paymentRemaining == 0);
        BEAST_EXPECT(state.loanPrincipal == Number{0});
        BEAST_EXPECT(state.vaultLoss == Number{0});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{0});
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    // A loan with a LateInterestRate of 100% and a LatePaymentFee of 3 is three instalments
    // behind and the borrower pays one. On top of the 200 of principal the vault receives the
    // late interest. The fee is the broker owner's. The payment is 250,020 seconds (2.5 intervals
    // of 100,000 plus two ledger closes) past its due date; a year is 31,536,000 seconds.
    //
    // - With fixLendingProtocolV1_2 the 800 still owed after the payment is charged for one
    //   interval and the 200 it repays for every overdue second; the next late payment charges
    //   the 800 from there:
    //   1,000 x 100,000 / 31,536,000 + 200 x 150,020 / 31,536,000 = 4.1223998, rounded up: 4.122400
    //   of an IOU, 5 of an MPT or XRP.
    // - Without it the whole 1,000 is charged for every overdue second:
    //   1,000 x 250,020 / 31,536,000 = 7.9280822, so 7.928082 of an IOU, 8 of an MPT or XRP.
    //
    // With the fix only the principal repaid comes off the paper loss, so it drops from 1,000 to
    // 800. Without it LoanPay unimpairs the loan before the payment, so the paper loss is 0.
    void
    testLatePenaltyKeepsLossOfStillLateLoan(AssetKind kind, bool fix)
    {
        using namespace test::jtx;

        testcase(
            "Lending: a late payment with a penalty lowers the paper loss by the principal "
            "it repays, " +
            getAssetKindName(kind) + (fix ? "" : ", without fixLendingProtocolV1_2"));

        Env env(*this, fix ? features() : fixedPrecisionAsIn350(features()));
        auto const impaired = setupImpairedLoan(
            env,
            {
                .kind = kind,
                .missedDueDates = 3,
                .paymentInterval = 100'000,
                .instalment = Number{211},
                .lateInterestRate = lending::kMaxLateInterestRate,
                .latePaymentFee = Number{3},
            });
        Number const lateInterest = [&] {
            if (fix)
                return kind == AssetKind::Iou ? Number(4'122'400, -6) : Number{5};
            return kind == AssetKind::Iou ? Number(7'928'082, -6) : Number{8};
        }();

        payLateInstalments(env, impaired);

        auto const state = readLoanLossState(env, impaired);
        BEAST_EXPECT(state.paymentRemaining == 4);
        BEAST_EXPECT(state.loanPrincipal == Number{800});
        BEAST_EXPECT(state.vaultAssetsDeployed == Number{800});
        BEAST_EXPECTS(
            state.vaultAssetsTotal == Number{10'000} + lateInterest,
            "AssetsTotal " + to_string(state.vaultAssetsTotal));
        BEAST_EXPECT(state.loanImpaired == fix);
        BEAST_EXPECT(state.vaultLoss == (fix ? Number{800} : Number{0}));
        checkVaultLoanSums(env, impaired.fixture, {impaired.loanKeylet});
    }

    enum class Penalty { Late, Close };

    // Late and close interest are not part of the schedule, so the amount due in one LoanPay can
    // need more digits than the vault's Open limit: at Scale 6 sixteen digits end at
    // 9,999,999,999.999999, at Scale 10 at 999,999.9999999999. computeLatePayment and
    // computeFullPayment asserted that this amount fits an STAmount at the loan's scale, which
    // aborted a debug build. It is a sum of parts on the loan's grid, and the payment is correct.
    void
    testPaymentDuePastSixteenDigits(
        Penalty penalty,
        std::uint8_t scale,
        Number const& deposit,
        Number const& principal)
    {
        using namespace test::jtx;
        using namespace loan;

        bool const late = penalty == Penalty::Late;
        testcase(
            std::string{"Lending: Scale "} + std::to_string(scale) + (late ? " late" : " full") +
            " payment whose amount due needs a 17th digit");

        Env env(*this, features());
        auto const [issuer, owner, depositor, asset] =
            setupIou(env, {.depositorTrust = deposit * 100, .depositorFunds = deposit * 10});

        std::uint32_t const day = 24 * 60 * 60;
        // A late payment is made inside one interval of its due date, so the whole principal is
        // charged for every overdue second with or without fixLendingProtocolV1_2. The late loan
        // carries no interest, so that its value over the long intervals fits the vault's limit.
        std::uint32_t const paymentInterval = late ? 731 * day : 30 * day;
        std::chrono::seconds const investmentWindow{late ? ((3 * 731) + 30) * day : 3 * 365 * day};
        auto const fixture =
            setupLendingVault(env, owner, depositor, asset, deposit, investmentWindow, scale);
        auto const loanKeylet = nextLoanKeylet(env, fixture);
        std::uint32_t const gracePeriod = 60;
        env(set(depositor, fixture.brokerKeylet.key, principal),
            kInterestRate(late ? TenthBips32{0} : percentageToTenthBips(10)),
            kLateInterestRate(lending::kMaxLateInterestRate),
            kCloseInterestRate(lending::kMaxCloseInterestRate),
            kGracePeriod(gracePeriod),
            kPaymentInterval(paymentInterval),
            kPaymentTotal(3),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;

        // Late: two years past the grace period, so late interest alone is twice the principal.
        // Close: five days in, so the 100% close interest about doubles what is owed.
        std::uint32_t const payAt = late
            ? loanSle->at(sfNextPaymentDueDate) + gracePeriod + (730 * day)
            : loanSle->at(sfStartDate) + (5 * day);
        env.close(NetClock::time_point{NetClock::duration{payAt}});

        Number const balanceBefore = env.balance(depositor, asset).value();
        env(
            pay(depositor,
                loanKeylet.key,
                asset(principal * 3).value(),
                late ? tfLoanLatePayment : tfLoanFullPayment));
        env.close();

        // What the borrower paid needs a 17th digit at the vault's Scale.
        BEAST_EXPECT(
            (balanceBefore - env.balance(depositor, asset).value() > Number{1, 16 - scale}));
        auto const loanAfter = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanAfter))
            return;
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == (late ? 2 : 0));
        checkVaultLoanSums(env, fixture, {loanKeylet}, "testPaymentDuePastSixteenDigits");
    }

    struct ScaleZeroCoarsened
    {
        AssetAccounts accounts;
        // Borrows the coarsening loan.
        test::jtx::Account borrower{"borrower"};
        // Borrows the small loans; a small balance so a unit-sized debit registers.
        test::jtx::Account small{"small"};
        CoarsenedVault coarsened;

        [[nodiscard]] Keylet const&
        coarseningLoan() const
        {
            return coarsened.loanKeylets.front();
        }

        [[nodiscard]] std::vector<Keylet>
        smallLoans() const
        {
            return std::vector<Keylet>(
                coarsened.loanKeylets.begin() + 1, coarsened.loanKeylets.end());
        }
    };

    // An IOU vault at Scale 0 (Open limit 9e15) with a 10% management fee. A zero-interest loan
    // for most of the deposit with 100% close interest is paid in full five days in, so the close
    // interest lifts AssetsTotal to 16,199,999,999,999,890: past the Open limit, onto the posterior
    // grid of 10. smallLoans, borrowed by small with a 10-day interval, are originated first,
    // because a coarsened vault refuses LoanSet.
    std::optional<ScaleZeroCoarsened>
    coarsenScaleZeroVault(test::jtx::Env& env, std::vector<ExtraLoan> smallLoans)
    {
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{1, 17},
                .ownerTrust = Number{1, 17},
                .depositorFunds = Number{9, 15},
            });
        test::jtx::Account const borrower{"borrower"};
        fundIouHolder(env, borrower, accounts, Number{1, 17}, Number{2, 16});
        test::jtx::Account const small{"small"};
        fundIouHolder(env, small, accounts, Number{1'000}, Number{100});

        std::uint32_t const day = 24 * 60 * 60;
        for (auto& loan : smallLoans)
        {
            loan.paymentInterval = 10 * day;
            loan.borrower = small;
        }
        auto coarsened = coarsenVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            {
                .scale = 0,
                .depositAmount = Number{8'999'999'999'999'900LL},
                .loanPrincipal = Number{7'999'999'999'999'999LL},
                .extraLoans = smallLoans,
                .managementFeeRate = TenthBips16(10'000),
                .coarsening = Coarsening::FullPayment,
                .borrower = borrower,
                .paymentInterval = 30 * day,
                .paymentTotal = 2,
                .payment = Number{16, 15},
            });

        for (auto const& loan : coarsened.loanKeylets)
        {
            if (!BEAST_EXPECT(env.le(loan)))
                return std::nullopt;
        }
        auto const vaultSle = env.le(coarsened.fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultSle) || !BEAST_EXPECT(getVaultBaseScale(vaultSle) == 0) ||
            !BEAST_EXPECT(getVaultScale(vaultSle) == 1))
            return std::nullopt;
        return ScaleZeroCoarsened{
            .accounts = accounts,
            .borrower = borrower,
            .small = small,
            .coarsened = std::move(coarsened),
        };
    }

    // At Scale 0 the full payment's vault credit needs 17 digits. It used to abort a debug
    // build. It is credited on the posterior grid of 10, leaves the vault past its Open limit
    // with nothing deployed, and the vault then refuses new loans.
    void
    testScaleZeroFullPaymentPastOpenLimit()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: Scale 0 full payment whose close interest lifts the vault past its Open "
            "limit");

        Env env(*this, features());
        auto const coarsened = coarsenScaleZeroVault(env, {});
        if (!coarsened)
            return;
        auto const& fixture = coarsened->coarsened.fixture;

        Number const expected{16'199'999'999'999'890LL};
        auto const after = snapshotVault(env, fixture.vaultKeylet, coarsened->accounts.asset);
        BEAST_EXPECT(after.available == expected);
        BEAST_EXPECT(after.total == expected);
        BEAST_EXPECT(after.vaultBalance == expected);
        BEAST_EXPECT(after.assetsDeployed == beast::kZero);
        checkVaultLoanSums(env, coarsened->coarsened, "Scale 0 full payment");

        env(set(coarsened->small, fixture.brokerKeylet.key, Number{1}),
            kPaymentInterval(100 * 24 * 60 * 60),
            kPaymentTotal(1),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2),
            Ter(tecLIMIT_EXCEEDED));
        env.close();
    }

    // A loan on a vault coarsened past its Open limit has a late installment whose vault part
    // floors to zero. Under fixLendingProtocolV1_2 the vault part rounds up to one grid step:
    // Amount must cover it, the Loan advances and the late fee still goes to the broker. Credits of
    // a step or more floor as usual. testCoarsenedVaultLateInstallmentBelowGridWithoutFix pins
    // the 3.5.0 rejection.
    //
    // The first loan is impaired each time it is late. A refused payment leaves the impairment
    // and the paper loss alone, and a payment that succeeds clears both.
    void
    testCoarsenedVaultLateInstallmentBelowGrid()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: on a coarsened vault, a late installment below the grid pays one grid step");

        Env env(*this, features());
        Number const lateFee{3};
        auto const coarsened = coarsenScaleZeroVault(
            env,
            {
                // Two installments of 1, below the grid of 10.
                ExtraLoan{.principal = Number{2}, .paymentTotal = 2},
                // The same, with a late fee the broker owner still collects.
                ExtraLoan{.principal = Number{2}, .paymentTotal = 2, .latePaymentFee = lateFee},
                // Two installments of 15: each credits one grid step.
                ExtraLoan{.principal = Number{30}, .paymentTotal = 2},
            });
        if (!coarsened)
            return;
        auto const& fixture = coarsened->coarsened.fixture;
        auto const& asset = coarsened->accounts.asset;
        auto const& owner = fixture.owner;
        auto const& small = coarsened->small;
        auto const loans = coarsened->smallLoans();
        Number const gridStep{10};

        struct PaymentEffect
        {
            Number available;
            Number deployed;
            Number loss;
            Number vaultBalance;
            Number borrowerCharged;
            Number ownerReceived;
            // Unset when the Loan is missing.
            std::optional<std::uint32_t> paymentRemaining;
            bool impaired = false;
        };
        auto const payLate = [&](Keylet const& loan, Number const& amount) {
            auto const before = snapshotVault(env, fixture.vaultKeylet, asset);
            Number const smallBefore = env.balance(small, asset).value();
            Number const ownerBefore = env.balance(owner, asset).value();
            env(pay(small, loan.key, asset(amount).value(), tfLoanLatePayment), Ter(tesSUCCESS));
            env.close();
            auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
            auto const loanSle = env.le(loan);
            return PaymentEffect{
                .available = after.available - before.available,
                .deployed = after.assetsDeployed - before.assetsDeployed,
                .loss = after.lossUnrealized - before.lossUnrealized,
                .vaultBalance = after.vaultBalance - before.vaultBalance,
                .borrowerCharged = smallBefore - env.balance(small, asset).value(),
                .ownerReceived = env.balance(owner, asset).value() - ownerBefore,
                .paymentRemaining = loanSle
                    ? std::optional<std::uint32_t>{loanSle->at(sfPaymentRemaining)}
                    : std::nullopt,
                .impaired = loanSle && loanSle->isFlag(lsfLoanImpaired),
            };
        };
        // Past every small loan's next due date, its grace period (coarsenVault's 60 s) and a
        // day more.
        auto const pastDue = [&] {
            std::uint32_t const gracePeriod = 60;
            std::uint32_t const margin = 24 * 60 * 60;
            std::uint32_t due = 0;
            for (auto const& loan : loans)
            {
                if (auto const sle = env.le(loan))
                    due = std::max<std::uint32_t>(due, sle->at(sfNextPaymentDueDate));
            }
            env.close(NetClock::time_point{NetClock::duration{due + gracePeriod + margin}});
        };

        // On time, the same installment still credits nothing and is refused: the borrower can
        // pay more installments at once.
        env(pay(small, loans[0].key, asset(Number{1}).value()), Ter(tecPRECISION_LOSS));
        env.close();

        // The first installments are late. Impairing the first loan books its principal of 2 as
        // a paper loss.
        pastDue();
        env(manage(owner, loans[0].key, tfLoanImpair));
        env.close();

        // An Amount that covers the installment but not the grid step is refused.
        env(pay(small, loans[0].key, asset(Number{1}).value(), tfLoanLatePayment),
            Ter(tecINSUFFICIENT_PAYMENT));
        env(pay(small, loans[1].key, asset(Number{1} + lateFee).value(), tfLoanLatePayment),
            Ter(tecINSUFFICIENT_PAYMENT));
        env.close();

        // The refused payment would have brought the first loan up to date. The loan is still
        // impaired and the vault still has its paper loss.
        if (auto const sle = env.le(loans[0]); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->isFlag(lsfLoanImpaired));
        BEAST_EXPECT(snapshotVault(env, fixture.vaultKeylet, asset).lossUnrealized == Number{2});

        // The payment brings the first loan up to date, so it gives back the whole paper loss.
        auto const roundedUp = payLate(loans[0], gridStep);
        BEAST_EXPECT(roundedUp.paymentRemaining == 1);
        BEAST_EXPECT(!roundedUp.impaired);
        BEAST_EXPECT(roundedUp.loss == Number{-2});
        BEAST_EXPECT(roundedUp.available == gridStep);
        BEAST_EXPECT(roundedUp.vaultBalance == gridStep);
        BEAST_EXPECT(roundedUp.deployed == Number{-1});
        BEAST_EXPECT(roundedUp.borrowerCharged == gridStep);
        BEAST_EXPECT(roundedUp.ownerReceived == beast::kZero);
        if (auto const sle = env.le(loans[0]); BEAST_EXPECT(sle))
            BEAST_EXPECT(sle->at(sfPrincipalOutstanding) == Number{1});

        auto const withFee = payLate(loans[1], gridStep + lateFee);
        BEAST_EXPECT(withFee.paymentRemaining == 1);
        BEAST_EXPECT(withFee.available == gridStep);
        BEAST_EXPECT(withFee.vaultBalance == gridStep);
        BEAST_EXPECT(withFee.deployed == Number{-1});
        BEAST_EXPECT(withFee.borrowerCharged == gridStep + lateFee);
        BEAST_EXPECT(withFee.ownerReceived == lateFee);

        auto const credited = payLate(loans[2], Number{15});
        BEAST_EXPECT(credited.paymentRemaining == 1);
        BEAST_EXPECT(credited.available == gridStep);
        BEAST_EXPECT(credited.vaultBalance == gridStep);
        BEAST_EXPECT(credited.deployed == Number{-15});
        BEAST_EXPECT(credited.borrowerCharged == gridStep);

        checkVaultLoanSums(env, coarsened->coarsened, "first late installments");

        // The final installments are late too; each closes its Loan. The first loan is impaired
        // again, for the principal of 1 it still owes.
        pastDue();
        env(manage(owner, loans[0].key, tfLoanImpair));
        env.close();

        auto const lastRoundedUp = payLate(loans[0], gridStep);
        BEAST_EXPECT(lastRoundedUp.paymentRemaining == 0);
        BEAST_EXPECT(!lastRoundedUp.impaired);
        BEAST_EXPECT(lastRoundedUp.loss == Number{-1});
        BEAST_EXPECT(lastRoundedUp.available == gridStep);
        BEAST_EXPECT(lastRoundedUp.deployed == Number{-1});
        BEAST_EXPECT(lastRoundedUp.borrowerCharged == gridStep);

        auto const lastWithFee = payLate(loans[1], gridStep + lateFee);
        BEAST_EXPECT(lastWithFee.paymentRemaining == 0);
        BEAST_EXPECT(lastWithFee.available == gridStep);
        BEAST_EXPECT(lastWithFee.deployed == Number{-1});
        BEAST_EXPECT(lastWithFee.borrowerCharged == gridStep + lateFee);
        BEAST_EXPECT(lastWithFee.ownerReceived == lateFee);

        auto const lastCredited = payLate(loans[2], Number{15});
        BEAST_EXPECT(lastCredited.paymentRemaining == 0);
        BEAST_EXPECT(lastCredited.available == gridStep);
        BEAST_EXPECT(lastCredited.deployed == Number{-15});
        BEAST_EXPECT(lastCredited.borrowerCharged == gridStep);

        checkVaultLoanSums(env, coarsened->coarsened, "final late installments");

        // Every Loan is paid off: delete them and the vault is back to cash only.
        env(del(coarsened->borrower, coarsened->coarseningLoan().key));
        for (auto const& loan : loans)
            env(del(small, loan.key));
        env.close();
        auto const end = snapshotVault(env, fixture.vaultKeylet, asset);
        BEAST_EXPECT(end.assetsDeployed == beast::kZero);
        BEAST_EXPECT(end.total == end.available);
        BEAST_EXPECT(end.vaultBalance == end.available);
        if (auto const broker = env.le(fixture.brokerKeylet); BEAST_EXPECT(broker))
        {
            BEAST_EXPECT(broker->at(sfDebtTotal) == beast::kZero);
            BEAST_EXPECT(broker->at(sfOwnerCount) == 0);
        }
    }

    // Without fixLendingProtocolV1_2, on a FixedPrecision vault created under LendingProtocolV1_3,
    // a late installment whose vault part floors to zero is rejected as in 3.5.0, however much is
    // sent.
    void
    testCoarsenedVaultLateInstallmentBelowGridWithoutFix()
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "Lending: without fixLendingProtocolV1_2, a late installment below the grid is "
            "rejected");

        Env env(*this, fixedPrecisionAsIn350(features()));
        Number const lateFee{3};
        auto const coarsened = coarsenScaleZeroVault(
            env,
            {
                ExtraLoan{.principal = Number{2}, .paymentTotal = 2},
                ExtraLoan{.principal = Number{2}, .paymentTotal = 2, .latePaymentFee = lateFee},
            });
        if (!coarsened)
            return;
        auto const& fixture = coarsened->coarsened.fixture;
        BEAST_EXPECT(getVaultVersion(env.le(fixture.vaultKeylet)) == VaultVersion::FixedPrecision);
        auto const& asset = coarsened->accounts.asset;
        auto const& small = coarsened->small;
        auto const loans = coarsened->smallLoans();
        Number const gridStep{10};

        std::uint32_t due = 0;
        for (auto const& loan : loans)
        {
            if (auto const sle = env.le(loan))
                due = std::max<std::uint32_t>(due, sle->at(sfNextPaymentDueDate));
        }
        env.close(NetClock::time_point{NetClock::duration{due + 60 + (24 * 60 * 60)}});

        auto const before = snapshotVault(env, fixture.vaultKeylet, asset);
        Number const smallBefore = env.balance(small, asset).value();
        env(pay(small, loans[0].key, asset(Number{1}).value(), tfLoanLatePayment),
            Ter(tecPRECISION_LOSS));
        env(pay(small, loans[0].key, asset(gridStep * 2).value(), tfLoanLatePayment),
            Ter(tecPRECISION_LOSS));
        env(pay(small, loans[1].key, asset(gridStep + lateFee).value(), tfLoanLatePayment),
            Ter(tecPRECISION_LOSS));
        env.close();

        for (auto const& loan : loans)
        {
            if (auto const sle = env.le(loan); BEAST_EXPECT(sle))
                BEAST_EXPECT(sle->at(sfPaymentRemaining) == 2);
        }
        auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
        BEAST_EXPECT(after.available == before.available);
        BEAST_EXPECT(after.assetsDeployed == before.assetsDeployed);
        BEAST_EXPECT(env.balance(small, asset).value() == smallBefore);
    }

    // ---- fixLendingProtocolV1_2 amortization factor ----
    //
    // The loans below lend 5,198,461,379.86 at
    // Scale 2, 30 installments 60 seconds apart. At these rates (1 + r)^n - 1
    // needs more digits than the old factor kept.
    static constexpr std::uint8_t kFactorScale = 2;
    static constexpr std::uint32_t kFactorTotal = 30;
    static constexpr std::uint32_t kFactorInterval = 60;
    static constexpr std::uint32_t kFactorGrace = 60;

    static Number
    factorPrincipal()
    {
        return Number{519'846'137'986LL, -2};
    }

    // TotalValueOutstanding - PrincipalOutstanding - ManagementFeeOutstanding.
    static Number
    interestDue(test::jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!loan)
            return Number{};
        return Number{loan->at(sfTotalValueOutstanding)} -
            Number{loan->at(sfPrincipalOutstanding)} - Number{loan->at(sfManagementFeeOutstanding)};
    }

    // PrincipalOutstanding after k payments on the exact schedule:
    // P * (f(n) - f(k)) / f(n), f(m) = (1 + r)^m - 1.
    static Number
    exactPrincipal(Number const& principal, Number const& rate, std::uint32_t k)
    {
        using xrpl::detail::computePowerMinusOneExact;
        Number const total = computePowerMinusOneExact(rate, kFactorTotal);
        return principal * (total - computePowerMinusOneExact(rate, k)) / total;
    }

    // Pays the 30 installments, one per ledger, and checks every payment
    // succeeds and that PrincipalOutstanding and each instalment's principal
    // part stay within one base unit of the exact schedule.
    void
    runInstalmentsOnSchedule(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        PrettyAsset const& asset,
        Keylet const& loanKeylet,
        Number const& rate)
    {
        using namespace test::jtx;

        auto const created = env.le(loanKeylet);
        if (!BEAST_EXPECT(created))
            return;
        Number const principal{created->at(sfPrincipalOutstanding)};
        // More than one rounded instalment and less than two.
        Number const amount = Number{created->at(sfPeriodicPayment)} + Number{1};
        Number const unit{1, -static_cast<int>(kFactorScale)};

        Number largestDrift;
        Number largestSplitError;
        for (std::uint32_t k = 1; k <= kFactorTotal; ++k)
        {
            Number const principalBefore{env.le(loanKeylet)->at(sfPrincipalOutstanding)};
            TER const ter = submitAndClose(
                env, loan::pay(fixture.depositor, loanKeylet.key, asset(amount).value()));
            if (!BEAST_EXPECTS(
                    ter == tesSUCCESS, "payment " + std::to_string(k) + " " + transToken(ter)))
                return;
            auto const after = env.le(loanKeylet);
            if (!BEAST_EXPECT(after))
                return;
            Number const principalAfter{after->at(sfPrincipalOutstanding)};
            Number const drift = abs(principalAfter - exactPrincipal(principal, rate, k));
            Number const splitError =
                abs((principalBefore - principalAfter) -
                    (exactPrincipal(principal, rate, k - 1) - exactPrincipal(principal, rate, k)));
            largestDrift = std::max(largestDrift, drift);
            largestSplitError = std::max(largestSplitError, splitError);
            log << "payment " << k << ": principal paid " << (principalBefore - principalAfter)
                << " drift " << drift << " split error " << splitError << std::endl;
        }
        log << "largest drift " << largestDrift << ", largest split error " << largestSplitError
            << std::endl;
        BEAST_EXPECT(largestDrift <= unit);
        BEAST_EXPECT(largestSplitError <= unit);
        auto const done = env.le(loanKeylet);
        if (BEAST_EXPECT(done))
            BEAST_EXPECT(done->at(sfPaymentRemaining) == 0);
    }

    // The split no longer drifts from the exact schedule.
    void
    testFactorSplitStaysExact()
    {
        testcase("Factor: installments stay on the exact schedule");
        using namespace test::jtx;

        Env env{*this, features()};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000'000'000LL},
                .depositorFunds = Number{2'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{1'000'000},
            kFactorScale);
        Keylet const loanKeylet = openLoan(
            env,
            fixture,
            factorPrincipal(),
            kFactorTotal,
            {
                .interestRate = TenthBips32(60),
                .paymentInterval = kFactorInterval,
                .gracePeriod = kFactorGrace,
            });
        runInstalmentsOnSchedule(
            env,
            fixture,
            accounts.asset,
            loanKeylet,
            loanPeriodicRate(TenthBips32(60), kFactorInterval));
    }

    // The third regular instalment and a late instalment succeed.
    void
    testFactorRegularAndLateSucceed()
    {
        testcase("Factor: regular and late installments succeed");
        using namespace test::jtx;

        Env env{*this, features()};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000'000'000LL},
                .depositorFunds = Number{2'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
        auto const& asset = accounts.asset;
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{1'000'000},
            kFactorScale);
        Keylet const loanKeylet = openLoan(
            env,
            fixture,
            factorPrincipal(),
            kFactorTotal,
            {
                .interestRate = TenthBips32(6),
                .paymentInterval = kFactorInterval,
                .gracePeriod = kFactorGrace,
            });
        Number const amount{173'282'047};

        for (int i = 1; i <= 3; ++i)
        {
            TER const ter = submitAndClose(
                env, loan::pay(fixture.depositor, loanKeylet.key, asset(amount).value()));
            BEAST_EXPECTS(
                ter == tesSUCCESS, "regular payment " + std::to_string(i) + " " + transToken(ter));
        }

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);
        env.close(NetClock::time_point{NetClock::duration{dueDate + kFactorGrace + 1}});
        TER const lateTer = submitAndClose(
            env,
            loan::pay(fixture.depositor, loanKeylet.key, asset(amount).value(), tfLoanLatePayment));
        BEAST_EXPECTS(lateTer == tesSUCCESS, "late payment " + transToken(lateTer));

        // The whole schedule of the loan stays on the exact schedule.
        Env env2{*this, features()};
        auto const accounts2 = setupIou(
            env2,
            {
                .depositorTrust = Number{10'000'000'000'000LL},
                .depositorFunds = Number{2'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
        auto const fixture2 = setupLendingVault(
            env2,
            accounts2.owner,
            accounts2.depositor,
            accounts2.asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{1'000'000},
            kFactorScale);
        Keylet const loan2 = openLoan(
            env2,
            fixture2,
            factorPrincipal(),
            kFactorTotal,
            {
                .interestRate = TenthBips32(6),
                .paymentInterval = kFactorInterval,
                .gracePeriod = kFactorGrace,
            });
        runInstalmentsOnSchedule(
            env2,
            fixture2,
            accounts2.asset,
            loan2,
            loanPeriodicRate(TenthBips32(6), kFactorInterval));
    }

    enum class ExtraInterest { Late, Overpayment };

    // A late or overpaid third instalment must not raise the interest due.
    void
    testFactorInterestDueNotRaised(ExtraInterest extra)
    {
        bool const overpayment = extra == ExtraInterest::Overpayment;
        testcase(
            overpayment ? "Factor: overpayment does not raise interest due"
                        : "Factor: late payment does not raise interest due");
        using namespace test::jtx;

        Env env{*this, features()};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000'000'000LL},
                .depositorFunds = Number{2'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
        auto const& asset = accounts.asset;
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{1'000'000},
            kFactorScale);

        auto const loanKeylet = nextLoanKeylet(env, fixture);
        env(loan::set(
                fixture.depositor,
                fixture.brokerKeylet.key,
                factorPrincipal(),
                overpayment ? tfLoanOverpayment : 0),
            loan::kInterestRate(TenthBips32(6)),
            loan::kLateInterestRate(overpayment ? TenthBips32(0) : percentageToTenthBips(100)),
            loan::kOverpaymentInterestRate(
                overpayment ? percentageToTenthBips(50) : TenthBips32(0)),
            loan::kGracePeriod(kFactorGrace),
            loan::kPaymentInterval(kFactorInterval),
            loan::kPaymentTotal(kFactorTotal),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2));
        env.close();

        Number const amount{173'282'047};
        for (int i = 1; i <= 2; ++i)
        {
            TER const ter = submitAndClose(
                env, loan::pay(fixture.depositor, loanKeylet.key, asset(amount).value()));
            BEAST_EXPECTS(
                ter == tesSUCCESS, "regular payment " + std::to_string(i) + " " + transToken(ter));
        }

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        if (!overpayment)
        {
            std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);
            env.close(NetClock::time_point{NetClock::duration{dueDate + 20}});
        }
        Number const interestBefore = interestDue(env, loanKeylet);
        TER const ter = submitAndClose(
            env,
            overpayment ? loan::pay(
                              fixture.depositor,
                              loanKeylet.key,
                              asset(amount + Number{10}).value(),
                              tfLoanOverpayment)
                        : loan::pay(
                              fixture.depositor,
                              loanKeylet.key,
                              asset(Number{180'000'000}).value(),
                              tfLoanLatePayment));
        BEAST_EXPECTS(ter == tesSUCCESS, "third payment " + transToken(ter));
        Number const interestAfter = interestDue(env, loanKeylet);
        std::stringstream msg;
        msg << "interest due went from " << interestBefore << " to " << interestAfter;
        BEAST_EXPECTS(interestAfter <= interestBefore, msg.str());
    }

    // Without fixLendingProtocolV1_2 the factor, and so PeriodicPayment, is the old one.
    // On a CashBasis vault the loan keeps the old PeriodicPayment.
    void
    testFactorUnchangedWithoutFix()
    {
        testcase("Factor: without fixLendingProtocolV1_2 PeriodicPayment is the old one");
        using namespace test::jtx;

        auto const run = [&](FeatureBitset const& amendments) {
            Env env{*this, amendments};
            auto const accounts = setupIou(
                env,
                {
                    .depositorTrust = Number{10'000'000'000'000LL},
                    .depositorFunds = Number{2'000'000'000'000LL},
                    .ownerFunds = Number{100},
                });
            auto const fixture = setupLendingVault(
                env,
                accounts.owner,
                accounts.depositor,
                accounts.asset,
                Number{1'000'000'000'000LL},
                std::chrono::seconds{1'000'000},
                kFactorScale);
            Keylet const loanKeylet = openLoan(
                env,
                fixture,
                factorPrincipal(),
                kFactorTotal,
                {
                    .interestRate = TenthBips32(60),
                    .paymentInterval = kFactorInterval,
                    .gracePeriod = kFactorGrace,
                });
            auto const loanSle = env.le(loanKeylet);
            struct Result
            {
                Number periodicPayment;
                Number expectedOld;
                Number expectedNew;
            };
            Number const rate = loanPeriodicRate(TenthBips32(60), kFactorInterval);
            auto const& rules = env.current()->rules();
            return Result{
                .periodicPayment = loanSle ? Number{loanSle->at(sfPeriodicPayment)} : Number{},
                .expectedOld = factorPrincipal() *
                    (rate * (1 + xrpl::detail::computePowerMinusOneHybrid(rate, kFactorTotal))) /
                    xrpl::detail::computePowerMinusOneHybrid(rate, kFactorTotal),
                .expectedNew =
                    xrpl::detail::loanPeriodicPayment(rules, factorPrincipal(), rate, kFactorTotal),
            };
        };

        // CashBasis vault: V1_1 without V1_3, and without the fix.
        auto const oldResult =
            run((testableAmendments() | featureLendingProtocolV1_1) - featureLendingProtocolV1_3 -
                fixLendingProtocolV1_2);
        BEAST_EXPECT(oldResult.periodicPayment == oldResult.expectedOld);
        log << "old PeriodicPayment " << oldResult.periodicPayment << std::endl;

        auto const newResult = run(features());
        BEAST_EXPECT(newResult.periodicPayment == newResult.expectedNew);
        BEAST_EXPECT(newResult.periodicPayment != oldResult.periodicPayment);
        log << "new PeriodicPayment " << newResult.periodicPayment << std::endl;
    }

    // The amount to pay a loan when a repro's amount is short of the instalment now due: the
    // instalment, or the whole value left at the last one. Counts the amounts raised.
    Number
    atLeastInstalment(
        test::jtx::Env& env,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet,
        std::int64_t amount,
        std::size_t& raised)
    {
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return Number{amount};
        Number const instalment = loan->at(sfPaymentRemaining) == 1
            ? Number{loan->at(sfTotalValueOutstanding)}
            : roundToAsset(
                  asset.raw(),
                  loan->at(sfPeriodicPayment),
                  loan->at(sfLoanScale),
                  Number::RoundingMode::Upward);
        if (Number{amount} >= instalment)
            return Number{amount};
        ++raised;
        return instalment;
    }

    // The repro LoanPayOverpaymentRoundsDown (FN-465). A loan of 10,000 at 20% in 24 payments
    // 30 days apart, with no fees, on a vault at Scale 0. 22 payments each pay the next
    // instalment plus a small amount chosen so the instalment after it rounds down; the last 2
    // pay the rest. Resetting the value to the new schedule on each overpayment dropped the
    // rounding the old schedule still owed the vault, so the loan was paid off for 12,124.
    // Exact amortization with the same prepayments costs 12,141.135. The overpayment now keeps
    // that rounding, so 11 of the amounts fall short of the instalment due and pay it instead,
    // and the loan costs 12,161. (Three of the overpayments are ignored: the rounding kept
    // would make the value more than the new rounded payments.)
    void
    testOverpaymentKeepsRounding()
    {
        testcase("Overpayments keep the rounding the schedule owes the vault");
        using namespace test::jtx;
        using namespace loan;

        Env env{*this, features()};
        Number const trustLimit{1, 31};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = trustLimit,
                .ownerTrust = trustLimit,
                .depositorFunds = Number{2, 15},
            });
        auto const& [issuer, owner, depositor, asset] = accounts;

        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1, 15},
            std::chrono::hours{20 * 365 * 24},
            /* scale */ 0);
        expectFixedPrecisionVault(env, fixture);

        Keylet const loanKeylet = nextLoanKeylet(env, fixture);
        env(set(depositor, fixture.brokerKeylet.key, Number{10'000}, tfLoanOverpayment),
            kInterestRate(TenthBips32(20'000)),
            kPaymentTotal(24),
            kPaymentInterval(2'592'000),
            kGracePeriod(60),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        Number const before = env.balance(depositor, asset).value();

        // The repro's amounts. Where one is now short of the instalment due, the borrower pays
        // the instalment instead: the rounding the repro's amounts left out is now owed.
        std::vector<std::int64_t> const amounts{
            542, 521, 505, 521, 504, 504, 531, 502, 525, 500, 533, 497,
            527, 529, 515, 493, 517, 504, 499, 475, 508, 470, 451, 451,
        };
        std::size_t raised = 0;
        for (std::size_t i = 0; i < amounts.size(); ++i)
        {
            auto const flags = i < 22 ? tfLoanOverpayment : 0u;
            env(
                pay(depositor,
                    loanKeylet.key,
                    asset(atLeastInstalment(env, asset, loanKeylet, amounts[i], raised)),
                    flags));
            env.close();
        }
        BEAST_EXPECT(raised == 11);
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanSle->at(sfPrincipalOutstanding) == Number{0});
        Number const paid = before - Number{env.balance(depositor, asset).value()};
        BEAST_EXPECTS(paid >= Number{12'141}, "paid " + to_string(paid));
        BEAST_EXPECT(paid == Number{12'161});
    }

    // The repro LoanPayManagementFeeAboveRate (FN-464). A loan of 10,000 at 20% in 360 payments
    // 30 days apart, under a broker with a ManagementFeeRate of 10%, on a vault at Scale 0. In
    // one ledger 91 payments pay it off; each pays one instalment or more, and 73 of them add a
    // small overpayment. When the fee left after an instalment rounded down, the instalments
    // paid the broker ahead of the schedule, and each overpayment recomputed the fee from the
    // new gross interest without giving that back: the broker got 4,873 of the 48,493 paid as
    // interest and fee, more than 10%. Now the fee left after an instalment rounds up, an
    // overpayment cuts the fee by its share of the drop in gross interest, and its penalty
    // interest rounds up. Where an amount is short of the instalment due, the borrower pays the
    // instalment instead, and then pays what is left. The broker gets 4,863 of 48,830.
    void
    testManagementFeeWithinRate()
    {
        testcase("The management fee stays within its rate after overpayments");
        using namespace test::jtx;
        using namespace loan;

        Env env{*this, features()};
        Number const trustLimit{1, 31};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = trustLimit,
                .ownerTrust = trustLimit,
                .depositorFunds = Number{2, 15},
            });
        auto const& [issuer, owner, depositor, asset] = accounts;

        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            Number{1, 15},
            std::chrono::seconds{946'000'000},
            /* scale */ 0,
            /* coverRateMinimum */ TenthBips32(0),
            /* coverRateLiquidation */ TenthBips32(0),
            /* managementFeeRate */ TenthBips16(10'000));
        expectFixedPrecisionVault(env, fixture);
        Number const vaultBefore = snapshotVault(env, fixture.vaultKeylet, asset).available;
        Number const ownerBefore = env.balance(owner, asset).value();

        Keylet const loanKeylet = nextLoanKeylet(env, fixture);
        env(set(depositor, fixture.brokerKeylet.key, Number{10'000}, tfLoanOverpayment),
            kInterestRate(TenthBips32(20'000)),
            kLateInterestRate(TenthBips32(10'607)),
            kCloseInterestRate(TenthBips32(44'036)),
            kOverpaymentInterestRate(TenthBips32(18'235)),
            kPaymentTotal(360),
            kPaymentInterval(2'592'000),
            kGracePeriod(60),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));

        // In the same ledger, the repro's 91 payments pay the loan off. Each pays one instalment
        // or more, and 73 of them add a small overpayment. A fee of 1 XRP covers the open
        // ledger's escalation.
        std::vector<std::int64_t> const amounts{
            1'165, 166, 171, 166,   166, 165, 10'165, 165,    10'163, 162, 163,    162, 163,
            163,   163, 164, 163,   162, 162, 163,    164,    163,    163, 164,    163, 163,
            164,   163, 163, 163,   164, 163, 163,    10'161, 168,    166, 166,    168, 166,
            168,   168, 168, 161,   167, 162, 1'160,  162,    161,    164, 10'160, 158, 157,
            159,   163, 159, 176,   176, 176, 162,    155,    162,    161, 174,    174, 173,
            159,   154, 154, 1'152, 150, 149, 151,    149,    149,    149, 149,    149, 149,
            149,   149, 151, 149,   149, 150, 1'148,  133,    133,    133, 133,    133, 134,
        };
        std::size_t raised = 0;
        for (std::size_t i = 0; i < amounts.size(); ++i)
        {
            if (env.le(loanKeylet)->at(sfPaymentRemaining) == 0)
                break;
            bool const overpay =
                i != 9 && i != 42 && i != 59 && i != 70 && (i < 72 || i > 79) && i < 85;
            env(pay(depositor,
                    loanKeylet.key,
                    asset(atLeastInstalment(env, asset, loanKeylet, amounts[i], raised)),
                    overpay ? tfLoanOverpayment : std::uint32_t{0}),
                Fee(XRP(1)));
        }
        // Each payment leaves one instalment fewer, so the loop ends unless a payment fails.
        while (env.le(loanKeylet)->at(sfPaymentRemaining) > 0)
        {
            env(pay(depositor,
                    loanKeylet.key,
                    asset(atLeastInstalment(env, asset, loanKeylet, 0, raised))),
                Fee(XRP(1)));
            if (!BEAST_EXPECT(env.ter() == tesSUCCESS))
                return;
        }
        env.close();
        BEAST_EXPECT(raised == 35);

        Number const interest =
            snapshotVault(env, fixture.vaultKeylet, asset).available - vaultBefore;
        Number const fee = env.balance(owner, asset).value() - ownerBefore;
        BEAST_EXPECTS(
            fee * Number{10} <= interest + fee,
            "fee " + to_string(fee) + ", interest " + to_string(interest));
        BEAST_EXPECT(fee == Number{4'863});
        BEAST_EXPECT(interest == Number{43'967});
    }

    // The loans of the management fee rate tests: 1,333 drops at 0.15% in 20 payments a year
    // apart, under a broker with no management fee (A) and one with 10% (B).
    static constexpr std::int64_t kFeeRatePrincipal = 1'333;
    static constexpr std::uint32_t kFeeRatePaymentTotal = 20;
    static constexpr std::uint32_t kFeeRatePaymentInterval = 365 * 24 * 60 * 60;
    static constexpr TenthBips32 kFeeRateInterestRate{150};
    static constexpr TenthBips16 kFeeRateManagementFeeRate{10'000};
    // B's instalment whose interest part rounds to 0 and whose fee part is left owed.
    static constexpr std::uint32_t kFeeDeferredInstalment = 7;

    // Two XRP vaults with 9 * 10^12 drops each, one per broker, and the same loan at each. Both
    // brokers have the same owner. Broker A charges no fee, so only B's payments move the owner's
    // balance.
    struct FeeRateLoans
    {
        LendingFixture feeFree;
        LendingFixture withFee;
        Keylet loanA;
        Keylet loanB;
    };

    FeeRateLoans
    setupFeeRateLoans(
        test::jtx::Env& env,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor)
    {
        using namespace test::jtx;

        PrettyAsset const asset{xrpIssue()};
        Number const deposit{9'000'000'000'000LL};
        std::chrono::seconds const window{946'000'000};
        auto const feeFree = setupLendingVault(env, owner, depositor, asset, deposit, window);
        auto const withFee = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            deposit,
            window,
            /* scale */ std::nullopt,
            /* coverRateMinimum */ TenthBips32(0),
            /* coverRateLiquidation */ TenthBips32(0),
            kFeeRateManagementFeeRate);
        expectFixedPrecisionVault(env, feeFree);
        expectFixedPrecisionVault(env, withFee);

        OpenLoanParams const terms{
            .interestRate = kFeeRateInterestRate,
            .paymentInterval = kFeeRatePaymentInterval,
            .gracePeriod = 60,
        };
        Keylet const loanA =
            openLoan(env, feeFree, Number{kFeeRatePrincipal}, kFeeRatePaymentTotal, terms);
        Keylet const loanB =
            openLoan(env, withFee, Number{kFeeRatePrincipal}, kFeeRatePaymentTotal, terms);
        return {.feeFree = feeFree, .withFee = withFee, .loanA = loanA, .loanB = loanB};
    }

    // Pays the loan's next instalment: PeriodicPayment rounded up to LoanScale, or the value left
    // at the last one.
    void
    payNextInstalment(
        test::jtx::Env& env,
        test::jtx::Account const& borrower,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet)
    {
        std::size_t raised = 0;
        env(test::jtx::loan::pay(
            borrower, loanKeylet.key, asset(atLeastInstalment(env, asset, loanKeylet, 0, raised))));
        env.close();
        BEAST_EXPECT(env.ter() == tesSUCCESS);
    }

    // Pays the instalments before kFeeDeferredInstalment on both loans.
    void
    payToFeeDeferredInstalment(
        test::jtx::Env& env,
        test::jtx::Account const& depositor,
        test::jtx::PrettyAsset const& asset,
        FeeRateLoans const& loans)
    {
        for (std::uint32_t paid = 1; paid < kFeeDeferredInstalment; ++paid)
        {
            payNextInstalment(env, depositor, asset, loans.loanA);
            payNextInstalment(env, depositor, asset, loans.loanB);
        }
    }

    // Loan B's 7th instalment has an interest part that rounds to 0. Its management fee used to
    // come out of the principal part: it paid 66 of principal and 1 of fee, so B owed 872 against
    // A's 871 and its payoff cost 1 drop more. Now the fee part only takes what is left after the
    // scheduled principal; the rest stays in ManagementFeeOutstanding for a later instalment.
    void
    testFeeRateKeepsPrincipal()
    {
        testcase("The management fee rate does not raise PrincipalOutstanding");
        using namespace test::jtx;

        Env env{*this, features()};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        env.fund(XRP(100'000'000), owner, depositor);
        env.close();
        PrettyAsset const asset{xrpIssue()};
        auto const loans = setupFeeRateLoans(env, owner, depositor);
        if (!BEAST_EXPECT(env.le(loans.loanA) && env.le(loans.loanB)))
            return;

        payToFeeDeferredInstalment(env, depositor, asset, loans);
        payNextInstalment(env, depositor, asset, loans.loanA);
        Number const principalBefore = env.le(loans.loanB)->at(sfPrincipalOutstanding);
        Number const feeBefore = env.le(loans.loanB)->at(sfManagementFeeOutstanding);
        payNextInstalment(env, depositor, asset, loans.loanB);

        // The 7th instalment on B pays 67 of principal and no fee, as on A.
        Number const principalA = env.le(loans.loanA)->at(sfPrincipalOutstanding);
        Number const principalB = env.le(loans.loanB)->at(sfPrincipalOutstanding);
        BEAST_EXPECTS(
            principalA == principalB, to_string(principalA) + " vs " + to_string(principalB));
        BEAST_EXPECT(principalB == Number{871});
        BEAST_EXPECT(principalBefore - principalB == Number{67});
        BEAST_EXPECT(Number{env.le(loans.loanB)->at(sfManagementFeeOutstanding)} == feeBefore);
    }

    // Loans A and B run their whole schedule. After each instalment B owes no more principal
    // than A. Only B's 7th instalment leaves more fee owed than the schedule's: 2 instead of 1.
    // The 8th pays it, and the last one clears the loan. The broker gets the
    // ManagementFeeOutstanding the loan started with and the vault the rest of
    // TotalValueOutstanding; both are within 1 drop of the schedule's 10% split of the interest.
    void
    testFeeDeferredToLaterInstalments()
    {
        testcase("A management fee left owed is paid by the end of the schedule");
        using namespace test::jtx;

        Env env{*this, features()};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        env.fund(XRP(100'000'000), owner, depositor);
        env.close();
        PrettyAsset const asset{xrpIssue()};
        auto const loans = setupFeeRateLoans(env, owner, depositor);
        auto const loanSle = env.le(loans.loanB);
        if (!BEAST_EXPECT(loanSle))
            return;
        Number const principal = loanSle->at(sfPrincipalOutstanding);
        Number const totalValue = loanSle->at(sfTotalValueOutstanding);
        Number const totalFee = loanSle->at(sfManagementFeeOutstanding);
        Number const periodicPayment = loanSle->at(sfPeriodicPayment);
        std::uint32_t const paymentTotal = loanSle->at(sfPaymentRemaining);
        Number const periodicRate =
            loanPeriodicRate(kFeeRateInterestRate, loanSle->at(sfPaymentInterval));
        // The schedule's management fee: 10% of the interest over all payments.
        Number const scheduledFee = (periodicPayment * kFeeRatePaymentTotal - principal) / 10;

        auto const vaultBefore = snapshotVault(env, loans.withFee.vaultKeylet, asset);
        Number const ownerBefore = env.balance(owner, asset).value();
        // Instalments that leave more fee owed than the schedule's, rounded up.
        std::uint32_t deferred = 0;
        // Each instalment pays one payment, so the loop ends after the loan's initial
        // PaymentRemaining unless a payment fails to advance the loan.
        std::uint32_t instalment = 0;
        while (env.le(loans.loanB)->at(sfPaymentRemaining) > 0)
        {
            if (!BEAST_EXPECTS(
                    instalment < paymentTotal,
                    "more than " + std::to_string(paymentTotal) + " instalments"))
                return;
            ++instalment;
            payNextInstalment(env, depositor, asset, loans.loanA);
            Number const ownerPaid = env.balance(owner, asset).value();
            payNextInstalment(env, depositor, asset, loans.loanB);
            Number const feePart = env.balance(owner, asset).value() - ownerPaid;
            auto const loanA = env.le(loans.loanA);
            auto const loanB = env.le(loans.loanB);
            Number const feeOwed = loanB->at(sfManagementFeeOutstanding);
            // The fee never holds principal back. Both loans have the same value left, so near the
            // end the fee B still owes takes room from its interest and then its principal, and B
            // can owe less principal than A.
            BEAST_EXPECT(loanB->at(sfPrincipalOutstanding) <= loanA->at(sfPrincipalOutstanding));
            BEAST_EXPECT(loanB->at(sfTotalValueOutstanding) == loanA->at(sfTotalValueOutstanding));
            Number const targetFee = roundToAsset(
                asset.raw(),
                computeTheoreticalLoanState(
                    env.current()->rules(),
                    periodicPayment,
                    periodicRate,
                    loanB->at(sfPaymentRemaining),
                    TenthBips32(kFeeRateManagementFeeRate.value()))
                    .managementFeeDue,
                loanB->at(sfLoanScale),
                Number::RoundingMode::Upward);
            if (feeOwed > targetFee)
                ++deferred;
            if (instalment == kFeeDeferredInstalment)
            {
                BEAST_EXPECT(feePart == Number{0});
                BEAST_EXPECT(feeOwed == Number{2});
                BEAST_EXPECT(targetFee == Number{1});
            }
            if (instalment == kFeeDeferredInstalment + 1)
            {
                BEAST_EXPECT(feePart == Number{1});
                BEAST_EXPECT(feeOwed == Number{1});
            }
        }
        BEAST_EXPECTS(deferred == 1, "deferred " + std::to_string(deferred));
        BEAST_EXPECT(instalment == paymentTotal);

        auto const loanAfter = env.le(loans.loanB);
        BEAST_EXPECT(loanAfter->at(sfPrincipalOutstanding) == Number{0});
        BEAST_EXPECT(loanAfter->at(sfTotalValueOutstanding) == Number{0});
        BEAST_EXPECT(loanAfter->at(sfManagementFeeOutstanding) == Number{0});
        BEAST_EXPECT(env.le(loans.withFee.brokerKeylet)->at(sfDebtTotal) == Number{0});

        Number const brokerGot = env.balance(owner, asset).value() - ownerBefore;
        auto const vaultAfter = snapshotVault(env, loans.withFee.vaultKeylet, asset);
        Number const vaultGot = vaultAfter.available - vaultBefore.available;
        BEAST_EXPECT(brokerGot == totalFee);
        BEAST_EXPECT(vaultGot == totalValue - totalFee);
        BEAST_EXPECT(abs(brokerGot - scheduledFee) <= Number{1});
        BEAST_EXPECT(abs(vaultGot - (totalValue - scheduledFee)) <= Number{1});
        BEAST_EXPECT(vaultAfter.assetsDeployed == Number{0});
        BEAST_EXPECT(vaultAfter.lossUnrealized == Number{0});
        BEAST_EXPECT(vaultAfter.total == vaultAfter.available + vaultAfter.assetsDeployed);
        BEAST_EXPECT(vaultAfter.available == vaultAfter.vaultBalance);
        checkVaultLoanSums(env, loans.withFee, {loans.loanB});
    }

    // A full payment while B's fee part is left owed. A full payment charges the management fee on
    // its own interest, not the fee owed, so the fee left owed by the 7th instalment is not
    // collected. The vault gets the same on both loans.
    void
    testFullPaymentWithFeeLeftOwed()
    {
        testcase("A full payment does not collect a management fee left owed");
        using namespace test::jtx;
        using namespace loan;

        Env env{*this, features()};
        Account const owner{"owner"};
        Account const depositor{"depositor"};
        env.fund(XRP(100'000'000), owner, depositor);
        env.close();
        PrettyAsset const asset{xrpIssue()};
        auto const loans = setupFeeRateLoans(env, owner, depositor);
        if (!BEAST_EXPECT(env.le(loans.loanA) && env.le(loans.loanB)))
            return;
        payToFeeDeferredInstalment(env, depositor, asset, loans);
        payNextInstalment(env, depositor, asset, loans.loanA);
        payNextInstalment(env, depositor, asset, loans.loanB);
        BEAST_EXPECT(Number{env.le(loans.loanB)->at(sfManagementFeeOutstanding)} == Number{2});

        struct Payoff
        {
            Number principal;
            Number vaultGot;
            Number deployedDrop;
            Number brokerGot;
        };
        auto const payOff = [&](LendingFixture const& fixture, Keylet const& loanKeylet) {
            auto const loanSle = env.le(loanKeylet);
            Number const principal = loanSle->at(sfPrincipalOutstanding);
            auto const before = snapshotVault(env, fixture.vaultKeylet, asset);
            Number const ownerBefore = env.balance(owner, asset).value();
            env(
                pay(depositor,
                    loanKeylet.key,
                    asset(Number{loanSle->at(sfTotalValueOutstanding)}),
                    tfLoanFullPayment));
            env.close();
            BEAST_EXPECT(env.ter() == tesSUCCESS);
            auto const after = snapshotVault(env, fixture.vaultKeylet, asset);
            auto const loanAfter = env.le(loanKeylet);
            BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(loanAfter->at(sfPrincipalOutstanding) == Number{0});
            BEAST_EXPECT(loanAfter->at(sfTotalValueOutstanding) == Number{0});
            BEAST_EXPECT(loanAfter->at(sfManagementFeeOutstanding) == Number{0});
            BEAST_EXPECT(after.assetsDeployed == Number{0});
            BEAST_EXPECT(after.total == after.available + after.assetsDeployed);
            BEAST_EXPECT(after.available == after.vaultBalance);
            return Payoff{
                .principal = principal,
                .vaultGot = after.available - before.available,
                .deployedDrop = before.assetsDeployed - after.assetsDeployed,
                .brokerGot = env.balance(owner, asset).value() - ownerBefore,
            };
        };
        auto const payoffA = payOff(loans.feeFree, loans.loanA);
        auto const payoffB = payOff(loans.withFee, loans.loanB);

        BEAST_EXPECT(payoffB.principal == Number{871});
        BEAST_EXPECT(payoffA.principal == payoffB.principal);
        BEAST_EXPECT(payoffB.deployedDrop == payoffB.principal);
        // The instalments were paid ahead of their due dates, so no interest has accrued and the
        // payoff charges none.
        BEAST_EXPECT(payoffB.vaultGot == payoffB.principal);
        BEAST_EXPECT(payoffB.vaultGot == payoffA.vaultGot);
        BEAST_EXPECT(payoffB.brokerGot == Number{0});
        checkVaultLoanSums(env, loans.withFee, {loans.loanB});
    }

    // A late LoanPay rounds the late interest to the vault asset before it compares the amount due
    // with the payment. Late interest above the largest XRP amount, 10^17 drops, cannot be built.
    // No payment can cover it, so the payment is insufficient.
    void
    testLateInterestAboveXrpRange()
    {
        using namespace test::jtx;
        using namespace loan;

        runWithAndWithoutFix(
            *this,
            "LoanPay late interest above the largest XRP amount",
            features(),
            tecINSUFFICIENT_PAYMENT,
            [this](FeatureBitset const& amendments, TER expected) {
                // Arrange: an XRP vault with 5 * 10^15 drops, all of it lent in one loan that is
                // 25 years late. Its late interest is about 1.25 * 10^17 drops.
                Env env(*this, amendments);
                Account const owner{"owner"};
                Account const depositor{"depositor"};
                env.fund(XRP(5'100'000'000LL), owner, depositor);
                env.close();
                PrettyAsset const asset{xrpIssue()};
                Number const principal{5'000'000'000'000'000LL};
                auto const fixture = setupLendingVault(
                    env, owner, depositor, asset, principal, std::chrono::seconds{946'000'000});
                Keylet const loanKeylet = openLoan(
                    env,
                    fixture,
                    principal,
                    1,
                    {.lateInterestRate = TenthBips32{percentageToTenthBips(100)}});
                std::uint32_t const dueDate = env.le(loanKeylet)->at(sfNextPaymentDueDate);
                std::chrono::seconds const twentyFiveYears{25 * 365 * 24 * 60 * 60};
                env.close(NetClock::time_point{NetClock::duration{dueDate}} + twentyFiveYears);

                // Act and Assert
                env(pay(depositor, loanKeylet.key, asset(principal).value(), tfLoanLatePayment),
                    Ter(expected));
            });
    }

    // AssetsTotal counts what is lent out on top of the cash the vault holds. Here the borrower
    // pays the late interest of the second loan partly with the XRP it borrowed in the third, so
    // the payment would take AssetsTotal above the largest XRP amount, 10^17 drops, while the
    // vault holds less than that. A FixedPrecision vault refuses it whatever the amendments, so
    // only Legacy and CashBasis vaults have a run without the fix.
    void
    testLatePaymentTakesAssetsTotalAboveXrpRange()
    {
        using namespace test::jtx;
        using namespace loan;

        for (VKind const kind : {VKind::Legacy, VKind::CashBasis, VKind::Fixed})
        {
            auto const runScenario = [&](FeatureBitset const& amendments, TER expected) {
                // Arrange: an XRP vault with 9 * 10^15 drops, all of it lent to the depositor in
                // three loans with a LateInterestRate of 100%.
                Env env(*this, amendments);
                Account const owner{"owner"};
                Account const depositor{"depositor"};
                env.fund(XRP(1'000'000), owner);
                env.fund(XRP(99'900'000'000LL), depositor);
                env.close();
                PrettyAsset const asset{xrpIssue()};
                auto const [vaultKeylet, brokerKeylet] = vaultAndBroker(
                    env,
                    kind,
                    owner,
                    depositor,
                    asset,
                    Number{9'000'000'000'000'000LL},
                    std::nullopt,
                    TenthBips16(0),
                    std::chrono::seconds{946'000'000});
                LendingFixture const fixture{
                    .vault = Vault{env},
                    .vaultKeylet = vaultKeylet,
                    .brokerKeylet = brokerKeylet,
                    .redemptionDate = {},
                    .owner = owner,
                    .depositor = depositor,
                };
                OpenLoanParams const terms{
                    .lateInterestRate = TenthBips32{percentageToTenthBips(100)},
                };
                Keylet const firstLoan =
                    openLoan(env, fixture, Number{100'000'000'000'000LL}, 1, terms);
                Keylet const secondLoan =
                    openLoan(env, fixture, Number{4'400'000'000'000'000LL}, 1, terms);
                openLoan(env, fixture, Number{4'500'000'000'000'000LL}, 1, terms);

                // The loans are 20.5 years late. The first is paid with its late interest, about
                // 2.15 * 10^15 drops in all. AssetsTotal is then about 1.1 * 10^16 drops.
                std::uint32_t const dueDate = env.le(firstLoan)->at(sfNextPaymentDueDate);
                std::chrono::seconds const late{646'488'000};
                env.close(NetClock::time_point{NetClock::duration{dueDate}} + late);
                env(
                    pay(depositor,
                        firstLoan.key,
                        asset(Number{3'000'000'000'000'000LL}).value(),
                        tfLoanLatePayment));
                env.close();

                // Act and Assert: the second loan is due about 9.46 * 10^16 drops, which the
                // depositor holds. About 9.02 * 10^16 drops of it is late interest, which would
                // take AssetsTotal to about 1.01 * 10^17 drops.
                env(pay(depositor,
                        secondLoan.key,
                        asset(Number{95'000'000'000'000'000LL}).value(),
                        tfLoanLatePayment),
                    Ter(expected));
            };

            std::string const name =
                kindName(kind) + " vault: LoanPay takes AssetsTotal above the largest XRP amount";
            if (kind == VKind::Fixed)
            {
                testcase(name);
                runScenario(conserveFeatures(kind), tecLIMIT_EXCEEDED);
            }
            else
            {
                runWithAndWithoutFix(
                    *this, name, conserveFeatures(kind), tecLIMIT_EXCEEDED, runScenario);
            }
        }
    }

public:
    enum class VKind { Legacy, CashBasis, Fixed };

    static std::string
    kindName(VKind kind)
    {
        switch (kind)
        {
            case VKind::Legacy:
                return "Legacy";
            case VKind::CashBasis:
                return "CashBasis";
            case VKind::Fixed:
                return "FixedPrecision";
        }
        return "";
    }

    // The amendments for a vault of kind, with fixLendingProtocolV1_2 on or off. Without the fix a
    // FixedPrecision vault comes from LendingProtocolV1_3, as in 3.5.0, and its loans are not held
    // to the size limit.
    static FeatureBitset
    conserveFeatures(VKind kind, bool fix = true)
    {
        auto const base = [&] {
            switch (kind)
            {
                case VKind::Legacy:
                    return features() - featureLendingProtocolV1_1 - featureLendingProtocolV1_3;
                case VKind::CashBasis:
                    return features() - featureLendingProtocolV1_3;
                case VKind::Fixed:
                    return features();
            }
            return features();
        }();
        if (fix)
            return base;
        if (kind == VKind::Fixed)
            return fixedPrecisionAsIn350(base);
        return base - fixLendingProtocolV1_2;
    }

    // A vault of kind with a deposit and a broker. Legacy uses an open-ended vault, which a broker
    // can only be set on before LendingProtocolV1_1.
    std::pair<Keylet, Keylet>
    vaultAndBroker(
        test::jtx::Env& env,
        VKind kind,
        test::jtx::Account const& owner,
        test::jtx::Account const& depositor,
        PrettyAsset const& asset,
        Number const& deposit,
        std::optional<std::uint8_t> scale,
        TenthBips16 managementFeeRate = TenthBips16(0),
        std::chrono::seconds investmentWindow = std::chrono::seconds{100'000'000})
    {
        using namespace test::jtx;
        if (kind == VKind::Legacy)
        {
            Vault const vault{env};
            auto [tx, keylet] = vault.create({.owner = owner, .asset = asset});
            if (scale)
                tx[sfScale] = *scale;
            env(tx);
            env.close();
            env(vault.deposit(
                {.depositor = depositor, .id = keylet.key, .amount = asset(deposit)}));
            env.close();
            auto const brokerKeylet =
                keylet::loanBroker(owner.id(), SeqProxy::rawSequence(env.seq(owner)));
            env(loan_broker::set(owner, keylet.key),
                loan_broker::kManagementFeeRate(managementFeeRate));
            env.close();
            return {keylet, brokerKeylet};
        }
        // A vault created under fixLendingProtocolV1_2 is FixedPrecision, so a CashBasis vault is
        // created before the fix, which is enabled after.
        bool const fixAfterVault = kind == VKind::CashBasis && env.enabled(fixLendingProtocolV1_2);
        if (fixAfterVault)
        {
            env.disableFeature(fixLendingProtocolV1_2);
            env.close();
        }
        auto const fixture = setupLendingVault(
            env,
            owner,
            depositor,
            asset,
            deposit,
            investmentWindow,
            scale,
            TenthBips32(0),
            TenthBips32(0),
            managementFeeRate);
        if (fixAfterVault)
        {
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();
        }
        if (kind == VKind::CashBasis)
        {
            BEAST_EXPECT(getVaultVersion(env.le(fixture.vaultKeylet)) == VaultVersion::CashBasis);
        }
        if (kind == VKind::Fixed)
        {
            BEAST_EXPECT(
                getVaultVersion(env.le(fixture.vaultKeylet)) == VaultVersion::FixedPrecision);
        }
        return {fixture.vaultKeylet, fixture.brokerKeylet};
    }

    // An IOU lending setup at Scale 2 (LoanScale -2, a size limit of 10^14).
    struct LimitSetup
    {
        test::jtx::Account issuer{"issuer"};
        test::jtx::Account owner{"owner"};
        test::jtx::Account depositor{"depositor"};
        test::jtx::Account borrower{"borrower"};
        PrettyAsset asset{issuer["USD"]};
        Keylet vault = keylet::skip();
        Keylet broker = keylet::skip();
        Keylet loan = keylet::skip();
        test::jtx::Account vaultAccount{"vault"};
        test::jtx::Account brokerAccount{"brokerPseudo"};
    };

    // Funds the accounts of s, with a borrower holding borrowerFunds and an owner holding
    // ownerFunds, and creates the vault and its broker. Neither amendment is changed.
    void
    setupLimitVault(
        test::jtx::Env& env,
        LimitSetup& s,
        VKind kind,
        Number const& deposit,
        Number const& borrowerFunds,
        std::optional<Number> const& ownerFunds,
        TenthBips16 managementFeeRate = TenthBips16(0))
    {
        using namespace test::jtx;

        // setupIou makes the same accounts s holds, as they are named alike.
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{1, 30},
                .ownerTrust = Number{1, 30},
                .depositorFunds = deposit,
                .ownerFunds = ownerFunds,
            });
        fundIouHolder(env, s.borrower, accounts, Number{1, 30}, borrowerFunds);
        std::tie(s.vault, s.broker) = vaultAndBroker(
            env, kind, s.owner, s.depositor, s.asset, deposit, std::uint8_t{2}, managementFeeRate);
        auto const brokerSle = env.le(s.broker);
        auto const vaultSle = env.le(s.vault);
        if (!BEAST_EXPECT(brokerSle) || !BEAST_EXPECT(vaultSle))
            return;
        s.vaultAccount = Account{"vault", vaultSle->at(sfAccount)};
        s.brokerAccount = Account{"brokerPseudo", brokerSle->at(sfAccount)};
        env.memoize(s.vaultAccount);
        env.memoize(s.brokerAccount);
    }

    // The LoanSet bound takes the last installment to be at most one loan unit more than the
    // rounded periodic payment R. Without fixLendingProtocolV1_2, where nothing is bounded, each
    // installment before it leaves the loan within 1.5 units of its theoretical
    // value, or pays R when capped, which only lowers the excess. So the last one is below the
    // periodic payment plus 1.5 units, which on the loan's grid is at most R plus one unit. These
    // schedules, at the coarse LoanScale -2 with interest and management fees that leave
    // shortages, reach R plus one unit then. With the fix each installment takes the value down
    // to the rounded-up schedule, which drops by at most R per installment, so the last one is R
    // and the extra unit is not needed.
    struct LastInstallmentCase
    {
        Number principal;
        std::uint32_t paymentTotal;
        TenthBips32 interestRate;
        std::uint32_t paymentInterval;
        TenthBips16 managementFeeRate;
        Number periodic;
        // The last installment without the fix.
        Number last;
    };

    void
    testLastInstallmentBound(VKind kind, LastInstallmentCase const& c, bool fix)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            "LoanPay last installment is at most one unit over the periodic payment, " +
            kindName(kind) + ", " + std::to_string(c.paymentTotal) + " installments" +
            (fix ? "" : ", amendment off"));

        Env env(*this, conserveFeatures(kind, fix));
        LimitSetup s;
        // A vault of 2 * 10^13 sets LoanScale -2 on every vault kind.
        setupLimitVault(
            env, s, kind, Number{2, 13}, Number{1'000'000}, std::nullopt, c.managementFeeRate);
        auto const& owner = s.owner;
        auto const& borrower = s.borrower;
        auto const& asset = s.asset;
        auto const& brokerKeylet = s.broker;
        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(set(borrower, brokerKeylet.key, c.principal),
            kInterestRate(c.interestRate),
            kGracePeriod(60),
            kPaymentInterval(c.paymentInterval),
            kPaymentTotal(c.paymentTotal),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        auto loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfLoanScale) == -2);
        Number const periodic =
            roundPeriodicPayment(asset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale));
        BEAST_EXPECT(periodic == c.periodic);

        for (std::uint32_t i = 1; i < c.paymentTotal; ++i)
        {
            env(pay(borrower, loanKeylet.key, asset(periodic).value()));
            env.close();
        }
        loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfPaymentRemaining) == 1);
        Number const last = loan->at(sfTotalValueOutstanding);
        BEAST_EXPECT(last == (fix ? c.periodic : c.last));
        BEAST_EXPECT((last <= periodic + Number{1, -2}));

        env(pay(borrower, loanKeylet.key, asset(last).value()));
        env.close();
        loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == beast::kZero);
    }

    void
    testLastInstallmentBounds()
    {
        std::vector<LastInstallmentCase> const cases{
            {
                .principal = Number{24'812'83, -2},
                .paymentTotal = 5,
                .interestRate = TenthBips32(56'075),
                .paymentInterval = 19'800,
                .managementFeeRate = TenthBips16(6'113),
                .periodic = Number{4'967'81, -2},
                .last = Number{4'967'82, -2},
            },
            {
                .principal = Number{37'469'14, -2},
                .paymentTotal = 6,
                .interestRate = TenthBips32(22'892),
                .paymentInterval = 35'498,
                .managementFeeRate = TenthBips16(8'049),
                .periodic = Number{6'250'49, -2},
                .last = Number{6'250'50, -2},
            },
            {
                .principal = Number{46'298'81, -2},
                .paymentTotal = 4,
                .interestRate = TenthBips32(43'181),
                .paymentInterval = 213'804,
                .managementFeeRate = TenthBips16(5'312),
                .periodic = Number{11'659'54, -2},
                .last = Number{11'659'55, -2},
            },
        };
        for (auto const kind : {VKind::Legacy, VKind::CashBasis, VKind::Fixed})
        {
            for (auto const& c : cases)
            {
                for (bool const fix : {false, true})
                    testLastInstallmentBound(kind, c, fix);
            }
        }
    }

    // LoanSet bounds each payment's fixed fees under fixLendingProtocolV1_2:
    // a regular or late payment's largest installment plus the service and late fees, and a full
    // payment's principal, close interest and close fee, must fit the size limit.
    struct BoundCase
    {
        std::string name;
        Number principal;
        std::uint32_t paymentTotal = 4;
        Number serviceFee{0};
        Number lateFee{0};
        Number closeFee{0};
        TenthBips32 closeInterestRate{0};
        TER ter = tesSUCCESS;
    };

    void
    testLoanSetSizeBound(VKind kind, bool mpt)
    {
        using namespace test::jtx;
        using namespace loan;

        bool const fixed = kind == VKind::Fixed;
        std::vector<BoundCase> cases;
        if (mpt)
        {
            // An MPT total must be at most kMaxMpTokenAmount. 1000 in 4 installments of 250, and
            // one more for the larger last installment.
            Number const max{static_cast<std::int64_t>(kMaxMpTokenAmount)};
            cases = {
                {
                    .name = "service fee at the limit",
                    .principal = Number{1'000},
                    .serviceFee = max - Number{251},
                },
                {
                    .name = "service fee one over the limit",
                    .principal = Number{1'000},
                    .serviceFee = max - Number{250},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "late fee one over the limit",
                    .principal = Number{1'000},
                    .lateFee = max - Number{250},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "close fee at the limit",
                    .principal = Number{1'000},
                    .closeFee = max - Number{1'000},
                },
                {
                    .name = "close fee one over the limit",
                    .principal = Number{1'000},
                    .closeFee = max - Number{999},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "single installment, service fee at the limit",
                    .principal = Number{1'000},
                    .paymentTotal = 1,
                    .serviceFee = max - Number{1'000},
                },
                {
                    .name = "two installments, service fee over only with the extra unit",
                    .principal = Number{1'000},
                    .paymentTotal = 2,
                    .serviceFee = max - Number{500},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "single installment, close fee at the maximum",
                    .principal = Number{1'000},
                    .paymentTotal = 1,
                    .closeFee = max,
                },
            };
        }
        else
        {
            // At LoanScale -2 a total must be below 10^14. 10^13 in 4 installments of
            // 2.5 * 10^12, and one unit more for the larger last installment.
            Number const fee{97'499'999'999'999'98LL, -2};
            Number const over = fee + Number{1, -2};
            cases = {
                {.name = "service fee at the limit", .principal = Number{1, 13}, .serviceFee = fee},
                // Over only with the last installment's extra unit.
                {
                    .name = "service fee one unit over the limit",
                    .principal = Number{1, 13},
                    .serviceFee = over,
                    .ter = tecPRECISION_LOSS,
                },
                {.name = "late fee at the limit", .principal = Number{1, 13}, .lateFee = fee},
                {
                    .name = "late fee one unit over the limit",
                    .principal = Number{1, 13},
                    .lateFee = over,
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "service and late fee together over the limit",
                    .principal = Number{1, 13},
                    .serviceFee = Number{5, 13},
                    .lateFee = Number{5, 13} - Number{25, 11},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "close fee at the limit",
                    .principal = Number{1, 13},
                    .closeFee = Number{89'999'999'999'999'99LL, -2},
                },
                {
                    .name = "close fee one unit over the limit",
                    .principal = Number{1, 13},
                    .closeFee = Number{9, 13},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "close fee over the limit with close interest",
                    .principal = Number{1, 13},
                    .closeFee = Number{88, 12},
                    .closeInterestRate = TenthBips32{20'000},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "close fee at the limit with close interest",
                    .principal = Number{1, 13},
                    .closeFee = Number{87'999'999'999'999'99LL, -2},
                    .closeInterestRate = TenthBips32{20'000},
                },
                // A single installment is the loan's whole value, so it has no extra unit, and it
                // can not be paid in full, so its close fee is not bounded.
                {
                    .name = "single installment, service fee at the limit",
                    .principal = Number{1, 13},
                    .paymentTotal = 1,
                    .serviceFee = Number{89'999'999'999'999'99LL, -2},
                },
                {
                    .name = "two installments, service fee over only with the extra unit",
                    .principal = Number{1, 13},
                    .paymentTotal = 2,
                    .serviceFee = Number{94'999'999'999'999'99LL, -2},
                    .ter = tecPRECISION_LOSS,
                },
                {
                    .name = "single installment, close fee past the limit",
                    .principal = Number{1, 13},
                    .paymentTotal = 1,
                    .closeFee = Number{95, 12},
                },
                {
                    .name = "two installments, close fee past the limit",
                    .principal = Number{1, 13},
                    .paymentTotal = 2,
                    .closeFee = Number{95, 12},
                    .ter = tecPRECISION_LOSS,
                },
                // A FixedPrecision vault at Scale 2 holds at most 9 * 10^13. The other vaults
                // hold just the principal, so their grid stays 0.01.
                {
                    .name = "small fees on a loan just under the limit",
                    .principal = fixed ? Number{89'999'999'999'999'99LL, -2}
                                       : Number{99'999'999'999'998'99LL, -2},
                    .paymentTotal = 1,
                    .serviceFee = Number{1, -2},
                    .lateFee = Number{1, -2},
                },
                {
                    .name = "no close fee on a loan just under the limit",
                    .principal = fixed ? Number{89'999'999'999'999'99LL, -2}
                                       : Number{99'999'999'999'998'99LL, -2},
                    .paymentTotal = 1,
                    .closeInterestRate = TenthBips32{100'000},
                },
            };
        }

        for (auto const& b : cases)
        {
            for (bool const fix : {true, false})
            {
                testcase(
                    "LoanSet size bound, " + kindName(kind) + (mpt ? " MPT: " : " IOU: ") + b.name +
                    (fix ? "" : ", amendment off"));

                Env env(*this, conserveFeatures(kind, fix));
                Number const deposit = [&] {
                    if (fixed)
                        return std::min(b.principal * 2, Number{9, 13});
                    return b.principal > Number{5, 13} ? b.principal : b.principal * 2;
                }();
                AssetAccounts accounts;
                if (mpt)
                {
                    // Not setupMpt: it sets MaximumAmount, and this keeps the default.
                    env.fund(XRP(1'000'000), accounts.issuer, accounts.owner, accounts.depositor);
                    env.close();
                    MPTTester token{env, accounts.issuer, kMptInitNoFund};
                    token.create({.flags = tfMPTCanTransfer});
                    accounts.asset = token.issuanceID();
                    token.authorize({.account = accounts.owner});
                    token.authorize({.account = accounts.depositor});
                    env(pay(accounts.issuer, accounts.depositor, accounts.asset(deposit)));
                    env.close();
                }
                else
                {
                    accounts = setupIou(
                        env,
                        {
                            .depositorTrust = Number{1, 30},
                            .ownerTrust = Number{1, 30},
                            .depositorFunds = deposit,
                        });
                }
                auto const& owner = accounts.owner;
                auto const& depositor = accounts.depositor;
                auto const [vaultKeylet, brokerKeylet] = vaultAndBroker(
                    env,
                    kind,
                    owner,
                    depositor,
                    accounts.asset,
                    deposit,
                    mpt ? std::nullopt : std::optional<std::uint8_t>{2});
                auto const brokerSle = env.le(brokerKeylet);
                if (!BEAST_EXPECT(brokerSle))
                    return;
                auto const loanKeylet = keylet::loan(
                    brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
                env(set(depositor, brokerKeylet.key, b.principal),
                    kInterestRate(TenthBips32(0)),
                    kLoanServiceFee(b.serviceFee),
                    kLatePaymentFee(b.lateFee),
                    kClosePaymentFee(b.closeFee),
                    kCloseInterestRate(b.closeInterestRate),
                    kGracePeriod(60),
                    kPaymentInterval(600),
                    kPaymentTotal(b.paymentTotal),
                    Sig(sfCounterpartySignature, owner),
                    Fee(env.current()->fees().base * 2),
                    Ter(fix ? b.ter : TER{tesSUCCESS}));
                env.close();
                auto const loan = env.le(loanKeylet);
                BEAST_EXPECT(static_cast<bool>(loan) == (!fix || isTesSuccess(b.ter)));
                if (loan)
                {
                    BEAST_EXPECT(loan->at(sfLoanScale) == (mpt ? 0 : -2));
                }
            }
        }
    }

    void
    testLoanSetSizeBounds()
    {
        for (auto const kind : {VKind::Legacy, VKind::CashBasis, VKind::Fixed})
        {
            for (bool const mpt : {false, true})
                testLoanSetSizeBound(kind, mpt);
        }
    }

    struct LimitLoan
    {
        Number principal;
        std::uint32_t paymentTotal = 10;
        std::uint32_t paymentInterval = 600;
        Number serviceFee{0};
        Number lateFee{0};
        Number closeFee{0};
        TenthBips32 lateInterestRate{0};
        std::uint32_t flags = 0;
        Number deposit{6, 13};
        Number borrowerFunds{3, 14};
    };

    void
    openLimitLoan(test::jtx::Env& env, LimitSetup& s, LimitLoan const& l)
    {
        using namespace test::jtx;
        using namespace loan;

        auto const brokerSle = env.le(s.broker);
        if (!BEAST_EXPECT(brokerSle))
            return;
        s.loan = keylet::loan(s.broker.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(set(s.borrower, s.broker.key, l.principal, l.flags),
            kInterestRate(TenthBips32(0)),
            kLoanServiceFee(l.serviceFee),
            kLatePaymentFee(l.lateFee),
            kClosePaymentFee(l.closeFee),
            kLateInterestRate(l.lateInterestRate),
            kGracePeriod(60),
            kPaymentInterval(l.paymentInterval),
            kPaymentTotal(l.paymentTotal),
            Sig(sfCounterpartySignature, s.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        BEAST_EXPECT(env.le(s.loan));
    }

    // A LimitSetup with an owner holding 1000, and the loan l.
    void
    setupLimitLoan(test::jtx::Env& env, LimitSetup& s, VKind kind, LimitLoan const& l)
    {
        setupLimitVault(env, s, kind, l.deposit, l.borrowerFunds, Number{1'000});
        openLimitLoan(env, s, l);
    }

    // One LoanPay offers four installments, each 5 * 10^12 plus a service fee of 2.3 * 10^13.
    // Three fit below 10^14 and the fourth would not, so under fixLendingProtocolV1_2 three are
    // paid. The rest of the amount is not used, even with the overpayment flag. Every amount fits
    // in 16 digits at 0.1, so the trust lines move exactly. With partialOffer the amount lies
    // between three and four installments, so the fourth is both too large and unaffordable, and
    // the rest must still not be applied as an overpayment, as it would take the total past the
    // limit.
    void
    testInstallmentLoopStop(VKind kind, bool overpayment, bool fix, bool partialOffer = false)
    {
        using namespace test::jtx;

        testcase(
            "LoanPay installments stop at the size limit, " + kindName(kind) +
            (overpayment ? ", rest as overpayment" : "") +
            (partialOffer ? ", offer between three and four installments" : "") +
            (fix ? "" : ", amendment off"));

        Env env(*this, conserveFeatures(kind, fix));
        LimitSetup s;
        Number const fee{23, 12};
        setupLimitLoan(
            env,
            s,
            kind,
            {
                .principal = Number{5, 13},
                .serviceFee = fee,
                .flags = overpayment ? tfLoanOverpayment : 0,
            });
        auto const loanBefore = env.le(s.loan);
        if (!BEAST_EXPECT(loanBefore))
            return;
        Number const installment = roundPeriodicPayment(
            s.asset.raw(), loanBefore->at(sfPeriodicPayment), loanBefore->at(sfLoanScale));
        BEAST_EXPECT((installment == Number{5, 12}));
        Number const amount = partialOffer ? Number{110, 12} : (installment + fee) * 4;
        auto const vaultBefore = env.le(s.vault);
        if (!BEAST_EXPECT(vaultBefore))
            return;
        Number const borrowerBefore = env.balance(s.borrower, s.asset).value();
        Number const vaultLineBefore = env.balance(s.vaultAccount, s.asset).value();
        Number const ownerBefore = env.balance(s.owner, s.asset).value();

        env(loan::pay(
            s.borrower, s.loan.key, s.asset(amount).value(), overpayment ? tfLoanOverpayment : 0));
        env.close();

        auto const loanAfter = env.le(s.loan);
        auto const vaultAfter = env.le(s.vault);
        if (!BEAST_EXPECT(loanAfter) || !BEAST_EXPECT(vaultAfter))
            return;
        std::uint32_t const paid = fix ? 3 : 4;
        Number const borrowerDebit = borrowerBefore - env.balance(s.borrower, s.asset).value();
        Number const vaultGain = env.balance(s.vaultAccount, s.asset).value() - vaultLineBefore;
        Number const ownerGain = env.balance(s.owner, s.asset).value() - ownerBefore;
        Number const principalPaid =
            Number{loanBefore->at(sfPrincipalOutstanding)} - loanAfter->at(sfPrincipalOutstanding);

        BEAST_EXPECT(
            loanAfter->at(sfPaymentRemaining) == loanBefore->at(sfPaymentRemaining) - paid);
        BEAST_EXPECT(ownerGain == fee * paid);
        // No overpayment: the rest of the amount is not charged.
        BEAST_EXPECT(principalPaid == installment * paid);
        if (fix)
        {
            BEAST_EXPECT((borrowerDebit == Number{84, 12}));
            BEAST_EXPECT((vaultGain == Number{15, 12}));
            BEAST_EXPECT((ownerGain == Number{69, 12}));
        }
        BEAST_EXPECT(vaultGain == principalPaid);
        BEAST_EXPECT(borrowerDebit == vaultGain + ownerGain);
        BEAST_EXPECT(
            Number{vaultAfter->at(sfAssetsAvailable)} - vaultBefore->at(sfAssetsAvailable) ==
            vaultGain);
    }

    void
    testInstallmentLoopStops()
    {
        for (auto const kind : {VKind::Legacy, VKind::CashBasis, VKind::Fixed})
        {
            for (bool const overpayment : {false, true})
            {
                testInstallmentLoopStop(kind, overpayment, true);
                testInstallmentLoopStop(kind, overpayment, true, true);
                testInstallmentLoopStop(kind, overpayment, false);
            }
            testOverpaymentWithinLimit(kind);
            testMptMaxPaymentStops(kind);
        }
    }

    // Three installments of 2.8 * 10^13 are paid and the rest of the amount is a small
    // overpayment. The total stays below 10^14, so under fixLendingProtocolV1_2 the overpayment
    // applies.
    void
    testOverpaymentWithinLimit(VKind kind)
    {
        using namespace test::jtx;

        testcase("LoanPay overpayment that fits the size limit, " + kindName(kind));

        Env env(*this, conserveFeatures(kind));
        LimitSetup s;
        Number const fee{23, 12};
        setupLimitLoan(
            env,
            s,
            kind,
            {
                .principal = Number{5, 13},
                .serviceFee = fee,
                .flags = tfLoanOverpayment,
            });
        auto const loanBefore = env.le(s.loan);
        if (!BEAST_EXPECT(loanBefore))
            return;
        Number const borrowerBefore = env.balance(s.borrower, s.asset).value();

        env(loan::pay(s.borrower, s.loan.key, s.asset(Number{85, 12}).value(), tfLoanOverpayment));
        env.close();

        auto const loanAfter = env.le(s.loan);
        if (!BEAST_EXPECT(loanAfter))
            return;
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == loanBefore->at(sfPaymentRemaining) - 3);
        Number const principalPaid =
            Number{loanBefore->at(sfPrincipalOutstanding)} - loanAfter->at(sfPrincipalOutstanding);
        BEAST_EXPECT((principalPaid == Number{16, 12}));
        BEAST_EXPECT((borrowerBefore - env.balance(s.borrower, s.asset).value() == Number{85, 12}));
    }

    // Two installments, each with a service fee of 4611686018427387903, so the second would take
    // the total to one more than the MPT maximum. Paying the maximum pays only the first.
    void
    testMptMaxPaymentStops(VKind kind)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase("LoanPay stops at the MPT maximum, " + kindName(kind));

        Env env(*this, conserveFeatures(kind));
        Number const max{static_cast<std::int64_t>(kMaxMpTokenAmount)};
        Number const fee{4'611'686'018'427'387'903LL};
        BEAST_EXPECT((fee + Number{1}) * 2 == max + Number{1});

        AssetAccounts accounts;
        // Not setupMpt: it sets MaximumAmount, and this keeps the default.
        env.fund(XRP(1'000'000), accounts.issuer, accounts.owner, accounts.depositor);
        env.close();
        MPTTester token{env, accounts.issuer, kMptInitNoFund};
        token.create({.flags = tfMPTCanTransfer});
        accounts.asset = token.issuanceID();
        token.authorize({.account = accounts.owner});
        token.authorize({.account = accounts.depositor});
        // The depositor deposits 2 and borrows them back, then holds the maximum.
        env(pay(accounts.issuer, accounts.depositor, accounts.asset(max)));
        env.close();

        auto const& owner = accounts.owner;
        auto const& depositor = accounts.depositor;
        auto const [vaultKeylet, brokerKeylet] =
            vaultAndBroker(env, kind, owner, depositor, accounts.asset, Number{2}, std::nullopt);
        auto const brokerSle = env.le(brokerKeylet);
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(set(depositor, brokerKeylet.key, Number{2}),
            kInterestRate(TenthBips32(0)),
            kLoanServiceFee(fee),
            kGracePeriod(60),
            kPaymentInterval(600),
            kPaymentTotal(2),
            Sig(sfCounterpartySignature, owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        auto const loanBefore = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanBefore))
            return;

        Asset const asset = accounts.asset.raw();
        Number const borrowerBefore = env.balance(depositor, asset).value();
        env(loan::pay(depositor, loanKeylet.key, accounts.asset(max).value()));
        env.close();

        auto const loanAfter = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanAfter))
            return;
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == loanBefore->at(sfPaymentRemaining) - 1);
        BEAST_EXPECT(env.balance(depositor, asset).value() == borrowerBefore - (fee + Number{1}));
    }

    // Pays amount on loan with flags, expects tesSUCCESS, and checks that the borrower's debit is
    // what the vault and the broker owner receive. Returns the borrower's debit.
    Number
    payLimitLoan(
        test::jtx::Env& env,
        LimitSetup const& s,
        Keylet const& loan,
        Number const& amount,
        std::uint32_t flags = 0)
    {
        using namespace test::jtx;

        Number const borrowerBefore = env.balance(s.borrower, s.asset).value();
        Number const vaultLineBefore = env.balance(s.vaultAccount, s.asset).value();
        Number const ownerBefore = env.balance(s.owner, s.asset).value();
        env(loan::pay(s.borrower, loan.key, s.asset(amount).value(), flags), Ter(tesSUCCESS));
        env.close();
        Number const borrowerDebit = borrowerBefore - env.balance(s.borrower, s.asset).value();
        Number const vaultGain = env.balance(s.vaultAccount, s.asset).value() - vaultLineBefore;
        Number const ownerGain = env.balance(s.owner, s.asset).value() - ownerBefore;
        BEAST_EXPECTS(
            borrowerDebit == vaultGain + ownerGain,
            to_string(borrowerDebit) + " " + to_string(vaultGain) + " " + to_string(ownerGain));
        return borrowerDebit;
    }

    // Loans created before fixLendingProtocolV1_2 with fixed fees LoanSet now rejects stay
    // repayable after it is enabled. Each fee is 10^14, the size limit at LoanScale -2, and each
    // installment is 2 * 10^12, so one installment with its fees is already past the limit. The
    // deposit stays below 10^14 so the vault does not raise the loans' scale.
    //
    // Loan A is paid by regular payments. A LoanPay offering three installments pays one, and
    // nine more single installments pay it off. Loan B is paid in full. Loan C makes a late
    // payment. Every amount is a multiple of 10^12, so the trust lines move exactly.
    //
    // A FixedPrecision vault created under LendingProtocolV1_3 without the fix, as in 3.5.0, can
    // hold such loans too. An MPT loan whose installment and fee pass the MPT maximum can not be
    // paid with or without the fix, as no account can hold it.
    void
    testPreFixLoanRepayable(VKind kind)
    {
        using namespace test::jtx;

        testcase(
            "Loans with oversized fees created before the fix stay repayable, " + kindName(kind));

        Env env(*this, conserveFeatures(kind, false));
        LimitSetup s;
        Number const fee{1, 14};
        Number const principal{2, 13};
        Number const installment{2, 12};
        setupLimitVault(env, s, kind, Number{9, 13}, Number{3, 15}, Number{1'000});

        openLimitLoan(env, s, {.principal = principal, .serviceFee = fee});
        Keylet const loanA = s.loan;
        openLimitLoan(env, s, {.principal = principal, .closeFee = fee});
        Keylet const loanB = s.loan;
        openLimitLoan(env, s, {.principal = principal, .lateFee = fee});
        Keylet const loanC = s.loan;
        for (auto const& loan : {loanA, loanB, loanC})
        {
            auto const sle = env.le(loan);
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECT(sle->at(sfLoanScale) == -2);
        }

        env.enableFeature(fixLendingProtocolV1_2);
        env.close();
        BEAST_EXPECT(env.current()->rules().enabled(fixLendingProtocolV1_2));

        // Loan A: the offer of three installments stops after the first.
        Number const firstDebit = payLimitLoan(env, s, loanA, (installment + fee) * 3);
        BEAST_EXPECTS(firstDebit == installment + fee, to_string(firstDebit));
        auto loanSle = env.le(loanA);
        if (!BEAST_EXPECT(loanSle))
            return;
        BEAST_EXPECTS(
            loanSle->at(sfPaymentRemaining) == 9, std::to_string(loanSle->at(sfPaymentRemaining)));
        for (int i = 0; i < 9; ++i)
            BEAST_EXPECT(payLimitLoan(env, s, loanA, installment + fee) == installment + fee);
        loanSle = env.le(loanA);
        if (!BEAST_EXPECT(loanSle))
            return;
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanSle->at(sfPrincipalOutstanding) == beast::kZero);

        // Loan B: a full payment of the principal and the close fee.
        Number const fullDebit = payLimitLoan(env, s, loanB, Number{2, 14}, tfLoanFullPayment);
        BEAST_EXPECTS(fullDebit == principal + fee, to_string(fullDebit));
        loanSle = env.le(loanB);
        if (!BEAST_EXPECT(loanSle))
            return;
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == 0);

        // Loan C: a late payment of one installment and the late fee.
        loanSle = env.le(loanC);
        if (!BEAST_EXPECT(loanSle))
            return;
        std::uint32_t const dueDate = loanSle->at(sfNextPaymentDueDate);
        env.close(NetClock::time_point{NetClock::duration{dueDate + 20}});
        Number const lateDebit = payLimitLoan(env, s, loanC, Number{2, 14}, tfLoanLatePayment);
        BEAST_EXPECTS(lateDebit == installment + fee, to_string(lateDebit));
        loanSle = env.le(loanC);
        if (!BEAST_EXPECT(loanSle))
            return;
        BEAST_EXPECT(loanSle->at(sfPaymentRemaining) == 9);
    }

    // The 16 digit unit of a balance, or 0 for a zero balance.
    static Number
    unitOf(Asset const& asset, Number const& value)
    {
        if (value == beast::kZero)
            return Number{0};
        return Number{1, STAmount{asset, value}.exponent()};
    }

    // A late payment whose total grows past the size limit from late interest. Fixed fees are
    // small, so LoanSet takes the loan. The payment is made 49,400,000 seconds late, inside one
    // interval, so the whole principal is charged for every overdue second with or without
    // fixLendingProtocolV1_2: 5 * 10^13 * 49,400,000 / 31,536,000 is about 7.8 * 10^13 of late
    // interest, on an instalment of 2.5 * 10^13. Two intervals fit the vault's investment window.
    // The payment succeeds, the invariants hold, and the value the trust lines create is within the
    // ledger's rounding: half a unit of the payment total plus half a unit of each line it touches.
    void
    testLateInterestPastLimit(VKind kind)
    {
        using namespace test::jtx;

        testcase("LoanPay late payment past the size limit from interest, " + kindName(kind));

        Env env(*this, conserveFeatures(kind));
        LimitSetup s;
        setupLimitLoan(
            env,
            s,
            kind,
            {
                .principal = Number{5'000'000'000'000'001LL, -2},
                .paymentTotal = 2,
                .paymentInterval = 49'500'000,
                .lateFee = Number{12'345, -2},
                .lateInterestRate = lending::kMaxLateInterestRate,
                .deposit = Number{9, 13},
                .borrowerFunds = Number{1, 15},
            });
        auto const loanBefore = env.le(s.loan);
        if (!BEAST_EXPECT(loanBefore))
            return;
        env.close(
            NetClock::time_point{
                NetClock::duration{loanBefore->at(sfNextPaymentDueDate) + 49'400'000}});

        auto const vaultBefore = env.le(s.vault);
        if (!BEAST_EXPECT(vaultBefore))
            return;
        Asset const asset = s.asset.raw();
        Number const b0 = env.balance(s.borrower, s.asset).value();
        Number const a0 = env.balance(s.vaultAccount, s.asset).value();
        Number const p0 = env.balance(s.owner, s.asset).value();
        Number const c0 = env.balance(s.brokerAccount, s.asset).value();

        env(loan::pay(s.borrower, s.loan.key, s.asset(Number{5, 14}).value(), tfLoanLatePayment));
        env.close();

        auto const loanAfter = env.le(s.loan);
        auto const vaultAfter = env.le(s.vault);
        if (!BEAST_EXPECT(loanAfter) || !BEAST_EXPECT(vaultAfter))
            return;
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == loanBefore->at(sfPaymentRemaining) - 1);
        Number const b1 = env.balance(s.borrower, s.asset).value();
        Number const a1 = env.balance(s.vaultAccount, s.asset).value();
        Number const p1 = env.balance(s.owner, s.asset).value();
        Number const debit = b0 - b1;
        Number const received = (a1 - a0) + (p1 - p0);
        Number const created = received - debit;
        auto const lineUnit = [&](Number const& before, Number const& after) {
            return std::max(unitOf(asset, before), unitOf(asset, after));
        };
        Number const bound =
            (unitOf(asset, debit) + lineUnit(b0, b1) + lineUnit(a0, a1) + lineUnit(p0, p1)) / 2;
        BEAST_EXPECT((debit > Number{1, 14}));
        BEAST_EXPECT((created < beast::kZero ? -created : created) <= bound);
        // The fee goes to the owner, so the broker's cover does not move.
        BEAST_EXPECT(env.balance(s.brokerAccount, s.asset).value() == c0);
        // The vault books exactly what its line gained.
        BEAST_EXPECT(
            Number{vaultAfter->at(sfAssetsAvailable)} - vaultBefore->at(sfAssetsAvailable) ==
            a1 - a0);
        if (kind == VKind::Fixed)
        {
            test::checkFixedPrecisionVaultAssetsDeployed(
                *this, env, s.vault, {s.broker}, {s.loan}, "late payment past the size limit");
        }
    }

    void
    testLateInterestPastLimits()
    {
        for (auto const kind : {VKind::Legacy, VKind::CashBasis, VKind::Fixed})
            testLateInterestPastLimit(kind);
    }

    FeatureBitset
    feeTestFeatures(bool fix) const
    {
        using namespace test::jtx;
        // With the fix the vault is FixedPrecision. Without it the vault is CashBasis.
        return fix ? (all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3)
                   : withoutFixedPrecision(all_ | featureLendingProtocolV1_1);
    }

    // A loan of principal with the given fee fields, borrowed by borrower and countersigned by the
    // broker owner. LoanSet is expected to return ter.
    template <class... Fields>
    static Keylet
    openLoanWithFees(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::Account const& borrower,
        Number const& principal,
        TenthBips32 interestRate,
        TER ter,
        Fields const&... fields)
    {
        using namespace test::jtx;
        using namespace loan;

        auto const loanKeylet = nextLoanKeylet(env, fixture);
        env(set(borrower, fixture.brokerKeylet.key, principal),
            kInterestRate(interestRate),
            fields...,
            kGracePeriod(kFeeTestGracePeriod),
            kPaymentInterval(kFeeTestPaymentInterval),
            kPaymentTotal(kFeeTestPaymentTotal),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2),
            Ter(ter));
        env.close();
        return loanKeylet;
    }

    // A fee more than 10^19 times the installment makes the vault receive an installment nobody
    // pays.
    //
    // 1. A closed-ended IOU vault at Scale 2 (base unit 0.01) takes a deposit of 1,000,000,000,000.
    // 2. Loan A lends 5,198,461,379.86 at an InterestRate of 1% in 30 installments 60 seconds
    // apart,
    //    with a LoanServiceFee of 10^30. LoanSet accepts the fee, which is exact at LoanScale. The
    //    borrower holds exactly 10^30.
    // 3. totalDue is the rounded installment of about 173,282,097 plus the fee. Number keeps 19
    //    digits, so the sum is 10^30 and the installment is lost.
    // 4. The borrower pays exactly totalDue, 10^30. The payment succeeds. The broker owner receives
    //    the fee of 10^30 and the vault receives the installment, but the borrower's trust line
    //    only drops by 10^30, because a 16-digit balance of 10^30 can't show the installment.
    //
    // The vault books an installment that no account paid. A LatePaymentFee of 10^30 on a late
    // payment does the same.
    //
    // With fixLendingProtocolV1_2, LoanSet rejects such a fee with tecPRECISION_LOSS. Without it
    // the behaviour above is unchanged.
    void
    testFeeSwampsInstallment(bool latePaymentFee, bool fix)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            std::string(
                latePaymentFee
                    ? "A huge LatePaymentFee makes the vault receive an unpaid installment"
                    : "A huge LoanServiceFee makes the vault receive an unpaid installment") +
            (fix ? " (fix: rejected at LoanSet)" : " (without the fix)"));

        // 10^30, the fee and the amount the borrower holds and pays.
        Number const hugeFee{1, 30};
        Env env{*this, feeTestFeatures(fix)};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000'000'000LL},
                .depositorFunds = Number{2'000'000'000'000LL},
                .ownerFunds = Number{100},
            });
        auto const& asset = accounts.asset;
        Account const borrower{"borrower"};
        fundIouHolder(env, borrower, accounts, Number{1, 31}, hugeFee);

        // 1. The vault and its broker.
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            asset,
            Number{1'000'000'000'000LL},
            std::chrono::seconds{1'000'000},
            std::uint8_t{2});

        // 2. Loan A.
        Keylet const loanA = openLoanWithFees(
            env,
            fixture,
            borrower,
            Number{519'846'137'986LL, -2},
            TenthBips32(1'000),
            fix ? TER{tecPRECISION_LOSS} : TER{tesSUCCESS},
            latePaymentFee ? kLatePaymentFee(hugeFee) : kLoanServiceFee(hugeFee));
        if (fix)
        {
            // No loan was created.
            BEAST_EXPECT(!env.le(loanA));
            return;
        }
        auto const loanBefore = env.le(loanA);
        if (!BEAST_EXPECT(loanBefore))
            return;
        if (latePaymentFee)
        {
            std::uint32_t const dueDate = loanBefore->at(sfNextPaymentDueDate);
            env.close(NetClock::time_point{NetClock::duration{dueDate + 20}});
        }

        // 3. and 4. The borrower pays exactly totalDue.
        auto const vaultBefore = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultBefore))
            return;
        Number const availableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const borrowerBefore = env.balance(borrower, asset).value();
        Number const ownerBefore = env.balance(accounts.owner, asset).value();
        env(pay(borrower,
                loanA.key,
                asset(hugeFee).value(),
                latePaymentFee ? tfLoanLatePayment : 0),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultAfter = env.le(fixture.vaultKeylet);
        auto const loanAfter = env.le(loanA);
        if (!BEAST_EXPECT(vaultAfter) || !BEAST_EXPECT(loanAfter))
            return;
        Number const vaultCredit = Number{vaultAfter->at(sfAssetsAvailable)} - availableBefore;
        Number const borrowerSpent = borrowerBefore - env.balance(borrower, asset).value();
        Number const ownerReceived = env.balance(accounts.owner, asset).value() - ownerBefore;
        // Without the fix the bug is unchanged: the borrower spends exactly 10^30, all of it
        // reaches the broker owner, and the vault still receives the installment nobody paid: the
        // value the loan paid down.
        Number const installment = Number{loanBefore->at(sfTotalValueOutstanding)} -
            loanAfter->at(sfTotalValueOutstanding);
        BEAST_EXPECTS(borrowerSpent == hugeFee, to_string(borrowerSpent));
        BEAST_EXPECTS(ownerReceived == hugeFee, to_string(ownerReceived));
        BEAST_EXPECTS(
            vaultCredit == installment, to_string(vaultCredit) + " " + to_string(installment));
        BEAST_EXPECT((installment > Number{173'282'097}));
    }

    // A ClosePaymentFee of 10^25 makes the full payment credit the vault with money nobody paid.
    //
    // 1. An IOU vault at Scale 6 holds AssetsAvailable = 3 * 10^9. Its broker has
    //    ManagementFeeRate = 10%.
    // 2. Loan A lends 1000 at InterestRate = 10% and CloseInterestRate = 100% in 30 installments 60
    //    seconds apart, with ClosePaymentFee = 10^25. LoanSet accepts the fee.
    // 3. The borrower pays loan A off in the next ledger, before any interest accrues. The full
    //    payment interest is 1000 * 100% = 1000, so the vault gets 1000 + 900 and the management
    //    fee is 100.
    // 4. The amount due is 10^25 + 2000, and the broker's part 10^25 + 100. Number keeps 19 digits,
    //    so both round to 10^25: the borrower pays 10^25 and the broker owner receives 10^25.
    // 5. The vault still receives 1900, and the broker never gets the management fee of 100.
    //
    // Same as testFeeSwampsInstallment, with ClosePaymentFee in place of LoanServiceFee.
    //
    // With fixLendingProtocolV1_2, LoanSet rejects such a fee with tecPRECISION_LOSS. Without it
    // the behaviour above is unchanged.
    void
    testCloseFeeSwampsPayoff(bool fix)
    {
        using namespace test::jtx;
        using namespace loan;

        testcase(
            std::string("A ClosePaymentFee of 10^25 credits the vault with money nobody paid") +
            (fix ? " (fix: rejected at LoanSet)" : " (without the fix)"));

        Number const closePaymentFee{1, 25};
        // 2 * 10^25, what the borrower holds and offers.
        Number const paymentAmount{2, 25};
        Env env{*this, feeTestFeatures(fix)};
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000'000LL},
                .ownerTrust = Number{1, 26},
                .depositorFunds = Number{3'000'000'000LL},
            });
        auto const& asset = accounts.asset;
        Account const borrower{"borrower"};
        fundIouHolder(env, borrower, accounts, Number{1, 26}, paymentAmount);

        // 1. The vault and its broker.
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            asset,
            Number{3'000'000'000LL},
            std::chrono::seconds{1'000'000},
            std::uint8_t{6},
            TenthBips32(0),
            TenthBips32(0),
            TenthBips16(10'000));

        // 2. Loan A.
        Keylet const loanA = openLoanWithFees(
            env,
            fixture,
            borrower,
            Number{1000},
            TenthBips32(10'000),
            fix ? TER{tecPRECISION_LOSS} : TER{tesSUCCESS},
            kCloseInterestRate(TenthBips32(100'000)),
            kClosePaymentFee(closePaymentFee));
        if (fix)
        {
            // No loan was created.
            BEAST_EXPECT(!env.le(loanA));
            return;
        }

        // 3. to 5. The borrower pays loan A off in the next ledger.
        auto const vaultBefore = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultBefore))
            return;
        Number const availableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const borrowerBefore = env.balance(borrower, asset).value();
        Number const ownerBefore = env.balance(accounts.owner, asset).value();
        env(pay(borrower, loanA.key, asset(paymentAmount).value(), tfLoanFullPayment),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultAfter = env.le(fixture.vaultKeylet);
        if (!BEAST_EXPECT(vaultAfter))
            return;
        Number const vaultReceived = Number{vaultAfter->at(sfAssetsAvailable)} - availableBefore;
        Number const borrowerSpent = borrowerBefore - env.balance(borrower, asset).value();
        Number const ownerReceived = env.balance(accounts.owner, asset).value() - ownerBefore;
        // Without the fix the bug is unchanged: the borrower spends exactly the fee, all of it
        // reaches the broker owner, and the vault still receives 1900 nobody paid.
        BEAST_EXPECTS(borrowerSpent == closePaymentFee, to_string(borrowerSpent));
        BEAST_EXPECTS(ownerReceived == closePaymentFee, to_string(ownerReceived));
        BEAST_EXPECTS(vaultReceived == Number{1'900}, to_string(vaultReceived));
    }

    void
    run() override
    {
        testLendingAssetsDeployedPayments();
        testLendingAssetsDeployedInterestPayoff();
        testLendingAssetsDeployedOverpayment();
        testLendingAssetsDeployedEarlyFullPayoff();
        testLendingAssetsDeployedIntegralAsset();
        testLateInterestCoarsensVault();
        testCoarsenedVaultCreditFlooring();
        testCoarseningPaymentCreditNeverExceedsPaid();
        testCoarsenedVaultSubUnitRemainderPayments();
        testCoarsenedVaultTerminalCloseWithFee();
        testFeeLegRoundsUnequally();
        testFeeLegRoundsUnequallyCashBasis();
        testCoarsenedVaultTerminalCloseFeeToCoverFloorsToZero();
        testCoarsenedVaultTerminalCloseFeeToCoverNonZero();
        testCoarsenedVaultCreditKeepsAvailableGridDigit();
        testCoarsenedVaultCreditCrossesPowerOfTen();
        testMinCoverBrokerLoanPayment();
        testVaultDeleteAllowedAfterLoanPayoff();
        testOriginationRejectedOnAlreadyCoarsenedVault();
        for (AssetKind const kind : kAssetKinds)
        {
            testLatePaymentKeepsLateLoanImpaired(kind);
            testLatePaymentUnimpairsLoanBroughtUpToDate(kind);
            testLatePaymentUnimpairsLateLoanWithoutFix(kind);
            testLatePaymentUnimpairsLateLoanOnCashBasis(kind);
            testDefaultClearsLossKeptByLatePayment(kind);
            testDefaultWithCoverClearsLossKeptByLatePayment(kind);
            testLatePaymentsCatchUpOneByOne(kind);
            testLatePaymentKeepsLossOfTwoLateLoans(kind);
            testLatePaymentKeepsLossOfOtherImpairedLoan(kind);
            testLatePaymentUnimpairsSingleInstalmentLoan(kind);
            testLatePaymentsPayOffOneByOne(kind);
            testLatePaymentUnimpairsLoanDueNow(kind);
            testLatePaymentKeepsLoanImpairedJustPastDue(kind);
            testStillLateLoanRejects(kind);
            testVaultDeletedAfterLateLoanEnds(kind, LoanEnding::PaidOff);
            testVaultDeletedAfterLateLoanEnds(kind, LoanEnding::Defaulted);
            testLoanImpairedAndCaughtUpRepeatedly(kind);
            testVaultOperationKeepsLossOfStillLateLoan(kind, Debit::Withdraw);
            testLateLoanPaidOffAfterVaultOperation(kind, Debit::Withdraw);
        }
        // XRP has no issuer, so it can not be clawed back.
        for (AssetKind const kind : {AssetKind::Iou, AssetKind::Mpt})
        {
            testVaultOperationKeepsLossOfStillLateLoan(kind, Debit::Clawback);
            testLateLoanPaidOffAfterVaultOperation(kind, Debit::Clawback);
        }
        for (AssetKind const kind : kAssetKinds)
        {
            testLatePaymentKeepsLossOfInterestLoan(kind, TenthBips16(0));
            testLatePaymentKeepsLossOfInterestLoan(kind, TenthBips16(10'000));
            testLatePaymentUnimpairsInterestLoanBroughtUpToDate(kind);
            testLastLateInstalmentUnimpairsInterestLoan(kind);
            testLatePenaltyKeepsLossOfStillLateLoan(kind, true);
            testLatePenaltyKeepsLossOfStillLateLoan(kind, false);
        }
        testScaleZeroFullPaymentPastOpenLimit();
        testCoarsenedVaultLateInstallmentBelowGrid();
        testCoarsenedVaultLateInstallmentBelowGridWithoutFix();
        testPaymentDuePastSixteenDigits(
            Penalty::Close, 6, Number{8'000'000'000LL}, Number{6'000'000'000LL});
        testPaymentDuePastSixteenDigits(
            Penalty::Late, 6, Number{8'000'000'000LL}, Number{6'000'000'000LL});
        testPaymentDuePastSixteenDigits(Penalty::Late, 10, Number{800'000}, Number{600'000});
        testLoanSetSizeBounds();
        testInstallmentLoopStops();
        testPreFixLoanRepayable(VKind::Legacy);
        testPreFixLoanRepayable(VKind::CashBasis);
        testPreFixLoanRepayable(VKind::Fixed);
        testLateInterestPastLimits();
        testLastInstallmentBounds();
        for (bool const fix : {false, true})
        {
            testFeeSwampsInstallment(false, fix);
            testFeeSwampsInstallment(true, fix);
        }
        testCloseFeeSwampsPayoff(false);
        testCloseFeeSwampsPayoff(true);
        testFactorSplitStaysExact();
        testFactorRegularAndLateSucceed();
        testFactorInterestDueNotRaised(ExtraInterest::Late);
        testFactorInterestDueNotRaised(ExtraInterest::Overpayment);
        testFactorUnchangedWithoutFix();
        testOverpaymentKeepsRounding();
        testManagementFeeWithinRate();
        testFeeRateKeepsPrincipal();
        testFeeDeferredToLaterInstalments();
        testFullPaymentWithFeeLeftOwed();
        testLateInterestAboveXrpRange();
        testLatePaymentTakesAssetsTotalAboveXrpRange();
    }
};

BEAST_DEFINE_TESTSUITE(LoanPayFixedPrecision, app, xrpl);

}  // namespace xrpl
