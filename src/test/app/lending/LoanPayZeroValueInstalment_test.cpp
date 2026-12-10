#include <test/app/lending/LoanFixedPrecisionBase.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/jss.h>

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

    // A FixedPrecision IOU vault at Scale 0 with a 10% ManagementFeeRate, and a borrower with
    // funds to repay.
    struct PayoffLoan
    {
        LendingFixture fixture;
        test::jtx::PrettyAsset asset;
    };

    static PayoffLoan
    setupVault(
        test::jtx::Env& env,
        std::chrono::seconds investmentWindow,
        TenthBips16 managementFeeRate = TenthBips16(10'000))
    {
        auto const accounts = setupIou(
            env,
            {
                .depositorTrust = Number{10'000'000},
                .depositorFunds = Number{2'000'000},
                .ownerFunds = Number{100},
            });
        auto const fixture = setupLendingVault(
            env,
            accounts.owner,
            accounts.depositor,
            accounts.asset,
            Number{1'000'000},
            investmentWindow,
            kScale,
            TenthBips32(0),
            TenthBips32(0),
            managementFeeRate);
        return {.fixture = fixture, .asset = accounts.asset};
    }

    // Submits a LoanPay that may cover several instalments, with the higher fee that needs.
    static TER
    payMany(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loan,
        Number const& amount,
        std::uint32_t flags)
    {
        json::Value tx =
            test::jtx::loan::pay(fixture.depositor, loan.key, asset(amount).value(), flags);
        tx[jss::Fee] = (env.current()->fees().base * 10).jsonClipped();
        return submitAndClose(env, tx);
    }

    struct OverpaymentCase
    {
        std::string name;
        // Four LoanPay of 54 before the overpaying LoanPay.
        bool prepayFour = false;
        Number overpayment;
        // What the overpaying LoanPay charges, and the loan it leaves with one instalment.
        Number charged;
        Number value;
        Number principal;
    };

    // An overpayment must not take the last unit of principal while an instalment is due. The
    // vault lends 312 at 10% in 6 payments 30 days apart. The instalment with 2 left pays
    // principal 53 and interest 1 and leaves value 54, principal 53 and fee 1. An overpayment of
    // 53 with it would take all the principal and leave a loan with an instalment due that no
    // LoanPay could pay and LoanDelete refuses, so it is ignored: the borrower pays only the
    // instalments. An overpayment of 52 leaves principal 1 and is applied.
    void
    testOverpaymentKeepsPrincipal(OverpaymentCase const& c)
    {
        testcase("An overpayment keeps principal while an instalment is due: " + c.name);

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        std::uint32_t const paymentTotal = 6;
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        auto const [fixture, asset] = setupVault(
            env, std::chrono::seconds{(paymentTotal + 2) * std::uint64_t{paymentInterval}});
        Keylet const loan = openLoan(
            env,
            fixture,
            Number{312},
            paymentTotal,
            {
                .interestRate = TenthBips32(10'000),
                .flags = tfLoanOverpayment,
                .paymentInterval = paymentInterval,
                .gracePeriod = kGracePeriod,
            });

        // The instalments the overpaying LoanPay covers.
        Number instalments{268};
        if (c.prepayFour)
        {
            for (std::uint32_t instalment = 1; instalment <= 4; ++instalment)
            {
                BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{54}) == tesSUCCESS);
                expectPrincipalWhileDue(env, loan, "instalment " + std::to_string(instalment));
            }
            BEAST_EXPECT(readLoan(env, loan).managementFee == Number{1});
            instalments = Number{54};
        }

        Number const balanceBefore = env.balance(fixture.depositor, asset).value();
        TER const result =
            payMany(env, fixture, asset, loan, instalments + c.overpayment, tfLoanOverpayment);
        logLoan(env, loan, fixture.vaultKeylet, "after the overpayment");
        BEAST_EXPECTS(result == tesSUCCESS, "overpayment returned " + transToken(result));
        expectPrincipalWhileDue(env, loan, "after the overpayment");
        BEAST_EXPECT(balanceBefore - env.balance(fixture.depositor, asset).value() == c.charged);

        LoanAmounts const last = readLoan(env, loan);
        BEAST_EXPECT(last.paymentRemaining == 1);
        BEAST_EXPECT(last.value == c.value);
        BEAST_EXPECT(last.principal == c.principal);
        BEAST_EXPECT(last.managementFee == Number{1});

        BEAST_EXPECT(payLoan(env, fixture, asset, loan, c.value) == tesSUCCESS);
        expectPrincipalWhileDue(env, loan, "after the final instalment");
        BEAST_EXPECT(readLoan(env, loan).paymentRemaining == 0);
    }

    // What a full payoff charges, and where it goes.
    struct PayoffSplit
    {
        Number charged;
        Number toVault;
        Number toBroker;
    };

    PayoffSplit
    payOff(
        test::jtx::Env& env,
        LendingFixture const& fixture,
        test::jtx::PrettyAsset const& asset,
        Keylet const& loan,
        Number const& amount)
    {
        Number const borrowerBefore = env.balance(fixture.depositor, asset).value();
        Number const brokerBefore = env.balance(fixture.owner, asset).value();
        Number const vaultBefore = env.le(fixture.vaultKeylet)->at(sfAssetsAvailable);
        BEAST_EXPECT(payLoan(env, fixture, asset, loan, amount, tfLoanFullPayment) == tesSUCCESS);
        BEAST_EXPECT(readLoan(env, loan).paymentRemaining == 0);
        return {
            .charged = borrowerBefore - env.balance(fixture.depositor, asset).value(),
            .toVault = Number{env.le(fixture.vaultKeylet)->at(sfAssetsAvailable)} - vaultBefore,
            .toBroker = env.balance(fixture.owner, asset).value() - brokerBefore,
        };
    }

    // Loan A's instalments hold the management fee of 1 back, so after 13 instalments of 1 the
    // loan is value 3, principal 2, fee 1. A full payoff charges principal and accrued interest
    // only, so the broker's held fee is forgiven: 2 to the vault, 0 to the broker. When the fee
    // left after an instalment rounded down the loan was principal 3, fee 0, and the payoff
    // charged 3, 1 of it to the broker. The vault gets the same either way.
    void
    testFullPayoffAfterHeldFee()
    {
        testcase("A full payoff after the instalments held the management fee back");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        auto const [fixture, asset, loan] = setupLoan(env, 0);
        for (std::uint32_t instalment = 1; instalment <= 13; ++instalment)
            BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{1}) == tesSUCCESS);

        LoanAmounts const before = readLoan(env, loan);
        BEAST_EXPECT(before.paymentRemaining == 3);
        BEAST_EXPECT(before.value == Number{3});
        BEAST_EXPECT(before.principal == Number{2});
        BEAST_EXPECT(before.managementFee == Number{1});

        PayoffSplit const split = payOff(env, fixture, asset, loan, Number{4});
        BEAST_EXPECT(split.charged == Number{2});
        BEAST_EXPECT(split.toVault == Number{2});
        BEAST_EXPECT(split.toBroker == Number{0});
    }

    // 80 at 7.918% in 4 payments 30 days apart, CloseInterestRate 0.001%. One instalment of 21 at
    // the start leaves value 61, principal 61: the theoretical principal rounded up. A full
    // payoff 2,134,673 seconds after the start charges that principal plus the accrued interest
    // rounded up: 62, for 83 in all, against 80.52 for exact amortization. Rounded down, the
    // interest was 1 unit less.
    void
    testFullPayoffPrincipalRounding()
    {
        testcase("A full payoff pays the principal and interest rounded up");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        std::uint32_t const paymentInterval = 2'592'000;
        auto const [fixture, asset] =
            setupVault(env, std::chrono::seconds{6 * std::uint64_t{paymentInterval}});
        Keylet const loan = nextLoanKeylet(env, fixture);
        env(loan::set(fixture.depositor, fixture.brokerKeylet.key, Number{80}, 0),
            loan::kInterestRate(TenthBips32(7'918)),
            loan::kCloseInterestRate(TenthBips32(1)),
            loan::kPaymentTotal(4),
            loan::kPaymentInterval(paymentInterval),
            loan::kGracePeriod(kGracePeriod),
            Sig(sfCounterpartySignature, fixture.owner),
            Fee(env.current()->fees().base * 2));
        env.close();
        NetClock::time_point const start{NetClock::duration{env.le(loan)->at(sfStartDate)}};
        Number const borrowerBefore = env.balance(fixture.depositor, asset).value();

        BEAST_EXPECT(payLoan(env, fixture, asset, loan, Number{21}) == tesSUCCESS);
        LoanAmounts const before = readLoan(env, loan);
        BEAST_EXPECT(before.value == Number{61});
        BEAST_EXPECT(before.principal == Number{61});

        env.close(start + std::chrono::seconds{2'134'673});
        PayoffSplit const split = payOff(env, fixture, asset, loan, Number{100});
        BEAST_EXPECT(split.charged == Number{62});
        BEAST_EXPECT(split.toBroker == beast::kZero);
        BEAST_EXPECT(borrowerBefore - env.balance(fixture.depositor, asset).value() == Number{83});
    }

    // Known limit: the broker can be paid a fraction of a unit above its rate. 1945 at 19.586% in 7
    // payments 30 days apart, ManagementFeeRate 8.628%. An instalment, a late instalment 2,592
    // seconds after its due date, the next instalment and a full payoff, all in that second. The
    // borrower pays 81 of gross interest and the broker gets 7, against 8.628% x 81 = 6.989.
    void
    testFeeAboveRateByFraction()
    {
        testcase("The broker can be paid a fraction of a unit above its rate");

        using namespace test::jtx;
        Env env{*this, all_ | featureLendingProtocolV1_1};
        std::uint32_t const paymentInterval = 2'592'000;
        auto const [fixture, asset] = setupVault(
            env, std::chrono::seconds{9 * std::uint64_t{paymentInterval}}, TenthBips16(8'628));
        Keylet const loan = openLoan(
            env,
            fixture,
            Number{1'945},
            7,
            {
                .interestRate = TenthBips32(19'586),
                .paymentInterval = paymentInterval,
                .gracePeriod = kGracePeriod,
            });
        Number const borrowerBefore = env.balance(fixture.depositor, asset).value();
        Number const brokerBefore = env.balance(fixture.owner, asset).value();
        auto const instalment = [&] {
            auto const loanSle = env.le(loan);
            return roundPeriodicPayment(
                asset.raw(), loanSle->at(sfPeriodicPayment), loanSle->at(sfLoanScale));
        };

        BEAST_EXPECT(payLoan(env, fixture, asset, loan, instalment()) == tesSUCCESS);
        NetClock::time_point const due{NetClock::duration{env.le(loan)->at(sfNextPaymentDueDate)}};
        env.close(due + std::chrono::seconds{2'592});
        BEAST_EXPECT(
            payLoan(env, fixture, asset, loan, instalment(), tfLoanLatePayment) == tesSUCCESS);
        BEAST_EXPECT(payLoan(env, fixture, asset, loan, instalment()) == tesSUCCESS);
        LoanAmounts const before = readLoan(env, loan);
        BEAST_EXPECT(before.paymentRemaining == 4);
        BEAST_EXPECT(before.value == Number{1'185});
        BEAST_EXPECT(before.principal == Number{1'138});
        BEAST_EXPECT(before.managementFee == Number{4});

        PayoffSplit const split = payOff(env, fixture, asset, loan, Number{2'000});
        Number const gross =
            borrowerBefore - env.balance(fixture.depositor, asset).value() - Number{1'945};
        Number const fee = env.balance(fixture.owner, asset).value() - brokerBefore;
        log << "fee above rate: payoff " << split.charged << ", gross interest " << gross
            << ", fee " << fee << std::endl;
        BEAST_EXPECT(gross == Number{81});
        BEAST_EXPECT(fee == Number{7});
        BEAST_EXPECT(fee * Number{100'000} > gross * Number{8'628});
    }

public:
    void
    run() override
    {
        testZeroValueInstalment();
        testTriggerInstalment(Trigger::WithFinal);
        testTriggerInstalment(Trigger::Late);
        testTriggerInstalment(Trigger::Overpayment);
        testOverpaymentKeepsPrincipal({
            .name = "after four instalments, overpaying 53",
            .prepayFour = true,
            .overpayment = Number{53},
            .charged = Number{54},
            .value = Number{54},
            .principal = Number{53},
        });
        testOverpaymentKeepsPrincipal({
            .name = "in one LoanPay, overpaying 53",
            .overpayment = Number{53},
            .charged = Number{268},
            .value = Number{54},
            .principal = Number{53},
        });
        testOverpaymentKeepsPrincipal({
            .name = "in one LoanPay, overpaying 52",
            .overpayment = Number{52},
            .charged = Number{320},
            .value = Number{2},
            .principal = Number{1},
        });
        testFullPayoffAfterHeldFee();
        testFullPayoffPrincipalRounding();
        testFeeAboveRateByFraction();
    }
};

BEAST_DEFINE_TESTSUITE(LoanPayZeroValueInstalment, app, xrpl);

}  // namespace xrpl
