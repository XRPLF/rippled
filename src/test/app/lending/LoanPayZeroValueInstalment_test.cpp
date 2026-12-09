#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <chrono>
#include <cstdint>
#include <ostream>
#include <string>

namespace xrpl {

// Every instalment of a loan whose PeriodicPayment is below one unit is worth one unit, so a late
// payment always moves the loan.
//
// Without fixLendingProtocolV1_2 an instalment could be worth 0, and a late payment of it failed
// LoanInvariant, so the loan could only be defaulted:
//
// AA = AssetsAvailable, TVO = TotalValueOutstanding, PO = PrincipalOutstanding,
// MFO = ManagementFeeOutstanding.
//
// 1. An IOU vault at Scale 0 holds AA = 10^6. Its broker has ManagementFeeRate = 10%.
// 2. Loan A lends PO = 6 at InterestRate = 14.5% and LateInterestRate = 100% in 16 yearly
//    installments. At LoanScale 0 TVO = 16 and MFO = 1.
// 3. Installments 1 to 3 are paid early, 1 of interest each.
// 4. Instalment 4 is paid 0.2 years late: 1 of interest + 1 of late interest, as
//    6 * 100% * 0.2 = 1.2 rounds to 1. Now TVO = 12, PO = 6 and MFO = 1.
// 5. The rounded schedule after instalment 5 is also TVO = 12, PO = 6, MFO = 1, so instalment 5 is
//    worth 0. Paid 0.2 years late it is only 1 of late interest. Then TVO' = TVO and PO' = PO, and
//    LoanInvariant fails with "loan pay must decrease PrincipalOutstanding or
//    TotalValueOutstanding on a non-full-repayment".
//
// With fixLendingProtocolV1_2 Guard 4 makes TVO exactly 16 units for a rounded PeriodicPayment of
// 1, and each instalment brings TVO down by one unit, so instalment 5 is worth 1. The late
// interest of 1.2 rounds up to 2.
class LoanPayZeroValueInstalment_test : public LoanFixedPrecisionBase
{
    static constexpr std::uint8_t kScale = 0;
    static constexpr std::uint32_t kPaymentTotal = 16;
    static constexpr std::uint32_t kPaymentInterval = 365 * 24 * 60 * 60;
    static constexpr std::uint32_t kGracePeriod = 60;
    // 0.2 years.
    static constexpr NetClock::duration kSecondsLate{kPaymentInterval / 5};

    // When an instalment is paid: before its due date, or after it.
    enum class Timing { Early, Late };

    static TER
    payLoan(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet,
        Number const& amount,
        std::uint32_t flags = 0)
    {
        return submitAndClose(
            env,
            test::jtx::loan::pay(fixture.depositor, loanKeylet.key, asset(amount).value(), flags));
    }

    // Closes the ledger 0.2 years after the next due date and pays amount late.
    TER
    payLate(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loanKeylet,
        Number const& amount)
    {
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return tefINTERNAL;
        NetClock::time_point const dueDate{NetClock::duration{loanSle->at(sfNextPaymentDueDate)}};
        env.close(dueDate + kSecondsLate);
        return payLoan(env, fixture, asset, loanKeylet, amount, tfLoanLatePayment);
    }

    void
    logLoan(
        test::jtx::Env& env,
        Keylet const& loanKeylet,
        Keylet const& vaultKeylet,
        std::string const& label)
    {
        auto const loanSle = env.le(loanKeylet);
        auto const vaultSle = env.le(vaultKeylet);
        if (!BEAST_EXPECT(loanSle) || !BEAST_EXPECT(vaultSle))
            return;
        log << label << ": PaymentRemaining " << loanSle->at(sfPaymentRemaining) << ", TVO "
            << Number{loanSle->at(sfTotalValueOutstanding)} << ", PO "
            << Number{loanSle->at(sfPrincipalOutstanding)} << ", MFO "
            << Number{loanSle->at(sfManagementFeeOutstanding)} << ", AA "
            << Number{vaultSle->at(sfAssetsAvailable)} << std::endl;
    }

    struct ZeroValueLoan
    {
        LendingFixture fixture;
        test::jtx::PrettyAsset asset;
        Keylet loan;
    };

    // Steps 1 and 2: the vault, its broker and loan A.
    ZeroValueLoan
    setupLoan(test::jtx::Env& env, std::uint32_t loanFlags)
    {
        using namespace test::jtx;
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000},
                .depositorFunds = Number{2'000'000},
                .ownerFunds = Number{100},
            });

        // 1. The vault and its broker. The Investment phase outlasts the loan.
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            Number{1'000'000},
            std::chrono::seconds{(kPaymentTotal + 2) * std::uint64_t{kPaymentInterval}},
            kScale,
            TenthBips32(0),
            TenthBips32(0),
            TenthBips16(10'000));

        // 2. Loan A.
        Keylet const loan = openLoan(
            env,
            fixture,
            Number{6},
            kPaymentTotal,
            {
                .interestRate = TenthBips32(14'500),
                .flags = loanFlags,
                .paymentInterval = kPaymentInterval,
                .gracePeriod = kGracePeriod,
                .lateInterestRate = TenthBips32(100'000),
            });
        logLoan(env, loan, fixture.vaultKeylet, "loan A created");
        return {.fixture = fixture, .asset = accounts.asset, .loan = loan};
    }

    struct LoanAmounts
    {
        std::uint32_t paymentRemaining = 0;
        Number value{};
        Number principal{};
        Number managementFee{};
    };

    LoanAmounts
    readLoan(test::jtx::Env& env, Keylet const& loan)
    {
        auto const loanSle = env.le(loan);
        if (!BEAST_EXPECT(loanSle))
            return LoanAmounts{};
        return {
            .paymentRemaining = loanSle->at(sfPaymentRemaining),
            .value = loanSle->at(sfTotalValueOutstanding),
            .principal = loanSle->at(sfPrincipalOutstanding),
            .managementFee = loanSle->at(sfManagementFeeOutstanding),
        };
    }

    // A loan with an instalment still due has principal left, and a paid-off loan owes nothing.
    void
    expectPrincipalWhileDue(test::jtx::Env& env, Keylet const& loan, std::string const& label)
    {
        LoanAmounts const state = readLoan(env, loan);
        if (state.paymentRemaining > 0)
        {
            BEAST_EXPECTS(state.principal > beast::kZero, label + ": no principal left");
            return;
        }
        BEAST_EXPECTS(state.value == beast::kZero, label + ": value left");
        BEAST_EXPECTS(state.principal == beast::kZero, label + ": principal left");
        BEAST_EXPECTS(state.managementFee == beast::kZero, label + ": fee left");
    }

    // With fixLendingProtocolV1_2 the vault's rounding keeps the management fee of 1 until the
    // instalment with 2 left: that instalment pays 0 of principal and 1 of fee, and the final one
    // the last unit of principal. Rounding the fee left up there too would put that unit of
    // principal in the instalment with 2 left and leave a loan with no principal and an instalment
    // due, which no LoanPay can pay.
    void
    expectTriggerSplit(LoanAmounts const& before, LoanAmounts const& after)
    {
        BEAST_EXPECT(before.paymentRemaining == 2);
        BEAST_EXPECT(after.paymentRemaining == 1);
        BEAST_EXPECT(before.value - after.value == Number{1});
        BEAST_EXPECT(before.principal - after.principal == beast::kZero);
        BEAST_EXPECT(before.managementFee - after.managementFee == Number{1});
        BEAST_EXPECT(after.principal == Number{1});
        BEAST_EXPECT(after.managementFee == beast::kZero);
    }

    void
    testZeroValueInstalment()
    {
        testcase(
            "Every instalment of a loan with PeriodicPayment below one unit is worth one unit");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const [fixture, asset, loanA] = setupLoan(env, 0);

        auto const valueOutstanding = [&] { return readLoan(env, loanA).value; };
        BEAST_EXPECT(valueOutstanding() == Number{kPaymentTotal});

        // Each instalment, paid early or late, takes exactly one unit off TVO. A late one also
        // pays two units of late interest: 6 x 100% x 0.2 = 1.2, rounded up.
        auto const payInstalment = [&](std::uint32_t instalment, Timing timing) {
            LoanAmounts const before = readLoan(env, loanA);
            TER const result = timing == Timing::Late
                ? payLate(env, fixture, asset, loanA, Number{3})
                : payLoan(env, fixture, asset, loanA, Number{1});
            std::string const label = "instalment " + std::to_string(instalment);
            logLoan(env, loanA, fixture.vaultKeylet, "after " + label);
            BEAST_EXPECTS(result == tesSUCCESS, label + " returned " + transToken(result));
            BEAST_EXPECT(before.value - valueOutstanding() == Number{1});
            expectPrincipalWhileDue(env, loanA, label);
            if (before.paymentRemaining == 2)
                expectTriggerSplit(before, readLoan(env, loanA));
        };

        // 3. Installments 1 to 3, paid early.
        for (std::uint32_t instalment = 1; instalment <= 3; ++instalment)
            payInstalment(instalment, Timing::Early);

        // 4 and 5. Installments 4 and 5, paid late.
        payInstalment(4, Timing::Late);
        payInstalment(5, Timing::Late);

        // The rest, paid early.
        for (std::uint32_t instalment = 6; instalment <= kPaymentTotal; ++instalment)
            payInstalment(instalment, Timing::Early);

        LoanAmounts const state = readLoan(env, loanA);
        BEAST_EXPECT(state.paymentRemaining == 0);
        BEAST_EXPECT(state.value == beast::kZero);
        BEAST_EXPECT(state.managementFee == beast::kZero);
    }

    // How the instalment with 2 left is paid.
    enum class Trigger { WithFinal, Late, Overpayment };

    // The same loan with its instalments paid early up to the one with 2 left, which is then paid
    // together with the final one in one LoanPay, late on its own, or with tfLoanOverpayment and
    // more than the two instalments. In every case the loan ends with nothing owed.
    void
    testTriggerInstalment(Trigger trigger)
    {
        using namespace test::jtx;
        std::string const name = [&] {
            switch (trigger)
            {
                case Trigger::WithFinal:
                    return "with the final instalment";
                case Trigger::Late:
                    return "late";
                case Trigger::Overpayment:
                    return "with tfLoanOverpayment";
            }
            return "";  // LCOV_EXCL_LINE
        }();
        testcase("The instalment with 2 left of a loan below one unit, paid " + name);

        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const [fixture, asset, loan] =
            setupLoan(env, trigger == Trigger::Overpayment ? tfLoanOverpayment : 0);

        for (std::uint32_t instalment = 1; instalment <= kPaymentTotal - 2; ++instalment)
        {
            BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{1}) == tesSUCCESS);
            expectPrincipalWhileDue(env, loan, "instalment " + std::to_string(instalment));
        }

        LoanAmounts const before = readLoan(env, loan);
        BEAST_EXPECT(before.paymentRemaining == 2);
        BEAST_EXPECT(before.principal == Number{1});
        BEAST_EXPECT(before.managementFee == Number{1});
        Number const balanceBefore = env.balance(fixture.depositor, asset).value();

        switch (trigger)
        {
            case Trigger::WithFinal:
                BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{2}) == tesSUCCESS);
                BEAST_EXPECT(
                    balanceBefore - env.balance(fixture.depositor, asset).value() == Number{2});
                break;
            case Trigger::Late:
                BEAST_EXPECT(payLate(env, fixture, asset, loan, Number{2}) == tesSUCCESS);
                expectTriggerSplit(before, readLoan(env, loan));
                expectPrincipalWhileDue(env, loan, "late instalment with 2 left");
                BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{1}) == tesSUCCESS);
                break;
            case Trigger::Overpayment:
                BEAST_EXPECT(
                    payLoan(env, fixture, asset, loan, Number{3}, tfLoanOverpayment) == tesSUCCESS);
                // Two instalments pay the loan off; nothing is left to overpay.
                BEAST_EXPECT(
                    balanceBefore - env.balance(fixture.depositor, asset).value() == Number{2});
                break;
        }

        expectPrincipalWhileDue(env, loan, "after the final instalment");
        BEAST_EXPECT(readLoan(env, loan).paymentRemaining == 0);
    }

public:
    void
    run() override
    {
        testZeroValueInstalment();
        testTriggerInstalment(Trigger::WithFinal);
        testTriggerInstalment(Trigger::Late);
        testTriggerInstalment(Trigger::Overpayment);
    }
};

BEAST_DEFINE_TESTSUITE(LoanPayZeroValueInstalment, app, xrpl);

}  // namespace xrpl
