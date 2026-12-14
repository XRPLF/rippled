#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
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
#include <xrpl/tx/transactors/lending/LoanSet.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace xrpl::test {

class LoanPay_test : public LoanTestBase
{
private:
    // An IOU environment with a funded issuer, lender and borrower.
    struct FixedPrecisionIOU
    {
        jtx::Env env;
        jtx::Account const issuer{"issuer"};
        jtx::Account const lender{"lender"};
        jtx::Account const borrower{"borrower"};
        jtx::PrettyAsset const asset;

        FixedPrecisionIOU(
            beast::unit_test::Suite& suite,
            FeatureBitset features,
            Number const& trustLimit,
            Number const& lenderAmount,
            Number const& borrowerAmount)
            : env{suite, features}, asset{issuer["USD"]}
        {
            using namespace jtx;
            env.fund(XRP(100'000), issuer, lender, borrower);
            env.close();
            env(trust(lender, asset(trustLimit)));
            env(trust(borrower, asset(trustLimit)));
            env(pay(issuer, lender, asset(lenderAmount)));
            env(pay(issuer, borrower, asset(borrowerAmount)));
            env.close();
        }
    };

    FeatureBitset
    fixedPrecisionFeatures() const
    {
        // featureLendingProtocolV1_3 is not needed for FixedPrecision.
        return (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_3;
    }

    // Scale-6 vault and no management fee; tests override what they need.
    static BrokerParameters
    fixedPrecisionBrokerParams()
    {
        BrokerParameters params;
        params.vaultScale = 6;
        params.managementFeeRate = TenthBips16{0};
        return params;
    }

    struct LoanShape
    {
        std::uint32_t paymentTotal = 0;
        std::uint32_t paymentInterval = 0;
        std::uint32_t flags = 0;
    };

    // Originates a loan on broker; extra adds LoanSet fields (interest rates,
    // fees).
    template <class Principal, class... Extra>
    Keylet
    originateLoan(
        jtx::Env& env,
        BrokerInfo const& broker,
        jtx::Account const& borrower,
        jtx::Account const& lender,
        Principal&& principal,
        LoanShape const& shape,
        Extra&&... extra)
    {
        using namespace jtx;
        using namespace loan;

        auto const loanKeylet = nextLoanKeylet(env, broker);
        env(set(borrower, broker.brokerID, std::forward<Principal>(principal), shape.flags),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(shape.paymentTotal),
            kPaymentInterval(shape.paymentInterval),
            Fee(env.current()->fees().base * 2),
            std::forward<Extra>(extra)...);
        env.close();
        return loanKeylet;
    }

    // Advances a year past the growth loan's start and pays it off in full at
    // the maximum close interest, which grows AssetsTotal.
    void
    payOffGrowthLoan(
        jtx::Env& env,
        BrokerInfo const& broker,
        jtx::Account const& borrower,
        Keylet const& growthLoan,
        Number const& maximum)
    {
        auto const growthState = getCurrentState(env, broker, growthLoan);
        using Duration = NetClock::duration;
        env.close(growthState.startDate + Duration{366 * 24 * 60 * 60});
        env(jtx::loan::pay(borrower, growthLoan.key, broker.asset(maximum), tfLoanFullPayment));
        env.close();
    }

    static Number
    scheduledInterest(SLE::const_pointer const& loan)
    {
        return loan->at(sfTotalValueOutstanding) - loan->at(sfPrincipalOutstanding) -
            loan->at(sfManagementFeeOutstanding);
    }

    // In FixedPrecision the vault's unpaid balance is exactly the debt owed.
    void
    expectPrincipalIsVaultDebt(SLE::const_pointer const& vault, SLE::const_pointer const& loan)
    {
        BEAST_EXPECT(
            vault->at(sfAssetsTotal) - vault->at(sfAssetsAvailable) ==
            loan->at(sfPrincipalOutstanding));
    }

#if LOAN_TODO
    void
    testLoanPayLateFullPaymentBypassesPenalties(FeatureBitset features)
    {
        testcase("LoanPay full payment skips late penalties");
        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;

        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();

        PrettyAsset const asset = issuer[iouCurrency];
        env(trust(lender, asset(100'000'000)));
        env(trust(borrower, asset(100'000'000)));
        env(pay(issuer, lender, asset(50'000'000)));
        env(pay(issuer, borrower, asset(5'000'000)));
        env.close();

        BrokerInfo broker{createVaultAndBroker(env, asset, lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);

        auto const brokerPreLoan = env.le(keylet::loanBroker(broker.brokerID));
        if (BEAST_EXPECT(brokerPreLoan); !brokerPreLoan.has_value())
            return;

        auto const loanSequence = brokerPreLoan->at(sfLoanSequence);
        auto const loanKeylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

        Number const principal = asset(1'000).value();
        Number const serviceFee = asset(2).value();
        Number const lateFee = asset(5).value();
        Number const closeFee = asset(4).value();

        env(set(borrower, broker.brokerID, principal),
            Sig(sfCounterpartySignature, lender),
            kLoanServiceFee(serviceFee),
            kLatePaymentFee(lateFee),
            kClosePaymentFee(closeFee),
            kInterestRate(percentageToTenthBips(12)),
            kLateInterestRate(percentageToTenthBips(24) / 10),
            kCloseInterestRate(percentageToTenthBips(5)),
            kPaymentTotal(12),
            kPaymentInterval(600),
            kGracePeriod(0),
            Fee(loanSetFee));
        env.close();

        auto state1 = getCurrentState(env, broker, loanKeylet);
        if (!BEAST_EXPECT(state1.paymentRemaining > 1))
            return;

        using D = NetClock::duration;
        using Tp = NetClock::time_point;
        auto const overdueClose = Tp{D{state1.nextPaymentDate + state1.paymentInterval}};
        env.close(overdueClose);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(brokerSle && loanSle))
            return;

        auto state = getCurrentState(env, broker, loanKeylet);

        TenthBips16 const managementFeeRate{brokerSle->at(sfManagementFeeRate)};
        TenthBips32 const interestRateValue{loanSle->at(sfInterestRate)};
        TenthBips32 const lateInterestRateValue{loanSle->at(sfLateInterestRate)};
        TenthBips32 const closeInterestRateValue{loanSle->at(sfCloseInterestRate)};

        Number const closePaymentFeeRounded =
            roundToAsset(broker.asset, loanSle->at(sfClosePaymentFee), state.loanScale);
        Number const latePaymentFeeRounded =
            roundToAsset(broker.asset, loanSle->at(sfLatePaymentFee), state.loanScale);

        auto const roundedLoanState = constructLoanState(
            state.totalValue, state.principalOutstanding, state.managementFeeOutstanding);
        Number const totalInterestOutstanding = roundedLoanState.interestDue;

        auto const periodicRate = loanPeriodicRate(interestRateValue, state.paymentInterval);
        auto const rawLoanState = computeTheoreticalLoanState(
            env.current()->rules(),
            state.periodicPayment,
            periodicRate,
            state.paymentRemaining,
            managementFeeRate);

        auto const parentCloseTime = env.current()->parentCloseTime();
        auto const startDateSeconds =
            static_cast<std::uint32_t>(state.startDate.time_since_epoch().count());

        // The full payment interest rounds up with fixLendingProtocolV1_2, down otherwise.
        bool const roundUp = env.current()->rules().enabled(fixLendingProtocolV1_2);
        Number const fullPaymentInterest = computeFullPaymentInterest(
            env.current()->rules(),
            rawLoanState.principalOutstanding,
            periodicRate,
            parentCloseTime,
            state.paymentInterval,
            state.previousPaymentDate,
            startDateSeconds,
            closeInterestRateValue);

        Number const roundedFullInterestAmount = roundToAsset(
            broker.asset,
            fullPaymentInterest,
            state.loanScale,
            roundUp ? Number::RoundingMode::Upward : Number::RoundingMode::Downward);
        Number const roundedFullManagementFee = computeManagementFee(
            env.current()->rules(),
            broker.asset,
            roundedFullInterestAmount,
            managementFeeRate,
            state.loanScale);
        Number const roundedFullInterest = roundedFullInterestAmount - roundedFullManagementFee;

        Number const trackedValueDelta =
            state.principalOutstanding + totalInterestOutstanding + state.managementFeeOutstanding;
        Number const untrackedManagementFee =
            closePaymentFeeRounded + roundedFullManagementFee - state.managementFeeOutstanding;
        Number const untrackedInterest = roundedFullInterest - totalInterestOutstanding;

        Number const baseFullDue = trackedValueDelta + untrackedInterest + untrackedManagementFee;
        BEAST_EXPECT(baseFullDue == roundToAsset(broker.asset, baseFullDue, state.loanScale));

        auto const overdueSeconds =
            parentCloseTime.time_since_epoch().count() - state.nextPaymentDate;
        if (!BEAST_EXPECT(overdueSeconds > 0))
            return;

        Number const overdueRate = loanPeriodicRate(lateInterestRateValue, overdueSeconds);
        Number const lateInterestRaw = state.principalOutstanding * overdueRate;
        Number const lateInterestRounded =
            roundToAsset(broker.asset, lateInterestRaw, state.loanScale);
        Number const lateManagementFeeRounded = computeManagementFee(
            env.current()->rules(),
            broker.asset,
            lateInterestRounded,
            managementFeeRate,
            state.loanScale);
        Number const penaltyDue =
            lateInterestRounded + lateManagementFeeRounded + latePaymentFeeRounded;
        BEAST_EXPECT(penaltyDue > Number{});

        auto const balanceBefore = env.balance(borrower, broker.asset).number();

        STAmount const paymentAmount{broker.asset.raw(), baseFullDue};
        env(pay(borrower, loanKeylet.key, paymentAmount, tfLoanFullPayment));
        env.close();

        if (auto const meta = env.meta(); BEAST_EXPECT(meta))
            BEAST_EXPECT(meta->at(sfTransactionResult) == tesSUCCESS);

        auto const balanceAfter = env.balance(borrower, broker.asset).number();
        Number const actualPaid = balanceBefore - balanceAfter;
        BEAST_EXPECT(actualPaid == baseFullDue);

        Number const expectedWithPenalty = baseFullDue + penaltyDue;
        BEAST_EXPECT(expectedWithPenalty > actualPaid);
        BEAST_EXPECT(expectedWithPenalty - actualPaid == penaltyDue);
    }
#endif

    void
    testOverpaymentManagementFee(FeatureBitset features)
    {
        testcase("testOverpaymentManagementFee");

        using namespace jtx;
        using namespace loan;

        Env env{*this, features};

        Account const lender{"lender"}, borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};

        auto const result = createVaultAndBroker(
            env,
            asset,
            lender,
            {
                .vaultDeposit = asset(100'000).value(),
                .managementFeeRate = TenthBips16(10'000),
            });

        auto const loanSetFee = Fee(env.current()->fees().base * 2);

        auto const brokerSle = env.le(result.brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet = keylet::loan(
            result.brokerKeylet().key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        env(loan::set(
                borrower, result.brokerKeylet().key, asset(10'000).value(), tfLoanOverpayment),
            Sig(sfCounterpartySignature, lender),
            loan::kPaymentInterval(86400 * 30),
            loan::kPaymentTotal(3),
            loan::kOverpaymentInterestRate(TenthBips32(percentageToTenthBips(20))),
            loanSetFee);

        // From calculator
        auto const expectedOverpaymentManagementFee = Number{33333, 0};
        auto const loanBrokerBalanceBefore = env.balance(lender);

        auto const loanPayFee = Fee(env.current()->fees().base * 2);
        env(pay(borrower, loanKeylet.key, asset(5'000).value(), tfLoanOverpayment), loanPayFee);
        env.close();

        BEAST_EXPECTS(
            env.balance(lender) - loanBrokerBalanceBefore == expectedOverpaymentManagementFee,
            "overpayment management fee mismatch; expected:" +
                to_string(expectedOverpaymentManagementFee) +
                " got: " + to_string(env.balance(lender) - loanBrokerBalanceBefore));
    }

    void
    testDosLoanPay(FeatureBitset features)
    {
        bool const feeCapped = features[fixCleanup3_1_3];

        // From FIND-005
        testcase << "DoS LoanPay: fee calculation " << (feeCapped ? "capped" : "uncapped");

        using namespace jtx;
        using namespace std::chrono_literals;
        using namespace lending;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();

        BEAST_EXPECT(feeCapped == env.current()->rules().enabled(fixCleanup3_1_3));

        PrettyAsset const iouAsset = issuer[iouCurrency_];
        env(trust(lender, iouAsset(100'000'000)));
        env(trust(borrower, iouAsset(100'000'000)));
        env(pay(issuer, lender, iouAsset(10'000'000)));
        env(pay(issuer, borrower, iouAsset(1'000)));
        env.close();

        BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};

        using namespace loan;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        Number const principalRequest{3959'37, -2};
        auto const baseFee = env.current()->fees().base;

        auto const createJson = env.json(
            set(borrower, broker.brokerID, principalRequest),
            Fee(loanSetFee),
            Json(sfCounterpartySignature, json::ValueType::Object),
            kClosePaymentFee(0),
            kGracePeriod(60),
            kInterestRate(TenthBips32(20930)),
            kLateInterestRate(TenthBips32(77049)),
            kLatePaymentFee(0),
            kLoanServiceFee(0),
            kOverpaymentFee(TenthBips32(7)),
            kOverpaymentInterestRate(TenthBips32(66653)),
            kPaymentInterval(60),
            kPaymentTotal(3239184));

        // There are enough payments due on this loan that it only needs to be
        // created once, and can be paid on multiple times. Just don't create a
        // gazillion test cases.
        auto const keylet = nextLoanKeylet(env, broker);

        env(createJson, Sig(sfCounterpartySignature, lender));
        env.close();

        auto const roundedPayment = [&] {
            auto const stateBefore = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(stateBefore.paymentRemaining == 3239184);
            BEAST_EXPECT(stateBefore.paymentRemaining > kLoanMaximumPaymentsPerTransaction);

            return roundToAsset(
                iouAsset,
                stateBefore.periodicPayment,
                stateBefore.loanScale,
                Number::RoundingMode::Upward);
        }();

        auto const test =
            [&](int const payFactor, int const feeFactor, TER const expectedTer = tesSUCCESS) {
                auto const stateBefore = getCurrentState(env, broker, keylet);
                BEAST_EXPECT(stateBefore.paymentRemaining <= 3239184);
                BEAST_EXPECT(stateBefore.paymentRemaining > kLoanMaximumPaymentsPerTransaction);

                Number const amount = roundedPayment * payFactor;
                auto const loanPayTx =
                    env.json(pay(borrower, keylet.key, STAmount{broker.asset, amount}));
                XRPAmount const payFee{baseFee * feeFactor};
                env(loanPayTx, Ter(expectedTer), Fee(payFee));
                env.close();
                auto const expectedChange = isTesSuccess(expectedTer)
                    ? std::min(kLoanMaximumPaymentsPerTransaction, payFactor)
                    : 0;

                auto const stateAfter = getCurrentState(env, broker, keylet);
                BEAST_EXPECT(
                    stateAfter.paymentRemaining == stateBefore.paymentRemaining - expectedChange);
            };

        static constexpr std::int64_t kMaxFeeIncrements =
            kLoanMaximumPaymentsPerTransaction / kLoanPaymentsPerFeeIncrement;

        TER const failWithoutFix = feeCapped ? (TER)tesSUCCESS : (TER)telINSUF_FEE_P;

        // * Amount well above threshold -> capped fee
        // The original test case - way over the limit - more fee is always ok
        test(1819878, 363976);
        // The capped fee is only sufficient if the amendment is enabled.
        test(1819878, kMaxFeeIncrements, failWithoutFix);

        // * Amount exactly at threshold -> capped fee
        test(kLoanMaximumPaymentsPerTransaction, kMaxFeeIncrements);
        // More fee is always ok
        test(kLoanMaximumPaymentsPerTransaction, kMaxFeeIncrements + 10);

        // * Amount below threshold -> normal calculation
        test(1, 1);
        test(kLoanPaymentsPerFeeIncrement * 2, 2);
        test(0, 0, temBAD_AMOUNT);
        test(0, 1, temBAD_AMOUNT);
        // Fee difference rounds evenly
        test(
            kLoanMaximumPaymentsPerTransaction - 10,
            ((kLoanMaximumPaymentsPerTransaction - 10) / kLoanPaymentsPerFeeIncrement) - 1,
            telINSUF_FEE_P);
        test(
            kLoanMaximumPaymentsPerTransaction - 10,
            ((kLoanMaximumPaymentsPerTransaction - 10) / kLoanPaymentsPerFeeIncrement));
        // More fee is always ok
        test(
            kLoanMaximumPaymentsPerTransaction - 10,
            ((kLoanMaximumPaymentsPerTransaction - 10) / kLoanPaymentsPerFeeIncrement) + 3);
        // Fee rounds up
        for (int under = 1; under < kLoanPaymentsPerFeeIncrement; ++under)
        {
            test(kLoanMaximumPaymentsPerTransaction - under, kMaxFeeIncrements - 1, telINSUF_FEE_P);
            test(kLoanMaximumPaymentsPerTransaction - under, kMaxFeeIncrements);
        }
        // Only when you get one less fee increment can you pay less
        test(
            kLoanMaximumPaymentsPerTransaction - kLoanPaymentsPerFeeIncrement,
            kMaxFeeIncrements - 1);
        // And again, more fee is always ok.
        test(kLoanMaximumPaymentsPerTransaction - kLoanPaymentsPerFeeIncrement, kMaxFeeIncrements);
    }

    // A LoanSet with InterestRate = 1 (0.001% annualized, the minimum non-zero
    // rate). At such a near-zero rate the closed-form payment factor
    // (1 + r)^n - 1 cancels catastrophically.
    //
    // Without fixCleanup3_2_0 the resulting amortization is degenerate and the
    // LoanSet is rejected with tecPRECISION_LOSS (no loan created). With the
    // amendment, computePowerMinusOneHybrid uses a numerically-stable series
    // expansion, so the loan is created and the scheduled payments
    // (2 * periodicPayment) cover the principal — no economic underpayment
    // (yield theft).
    //
    // The test runs the same LoanSet under both amendment settings and pins the
    // exact outcome for each.
    void
    testLoanSetNearZeroInterestRateSucceeds()
    {
        testcase("LoanSet near-zero interest rate covers principal");

        using namespace jtx;
        using namespace loan;

        Number const principalRequested{1000};

        struct Result
        {
            TER ter = tesSUCCESS;
            bool created = false;
            std::int32_t loanScale = 0;
            Number principal;
            Number totalValue;
            Number managementFee;
            Number periodicPayment;
        };

        auto const runScenario = [&](FeatureBitset features, TER expectedTer) -> Result {
            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"vaultOwner"};
            Account const borrower{"borrower"};

            PrettyAsset const iouAsset = createFundedRippleIouAsset(env, issuer, lender, borrower);

            auto const broker = createVaultAndBroker(
                env,
                iouAsset,
                lender,
                {.vaultDeposit = 100'000, .debtMax = 0, .managementFeeRate = TenthBips16{0}});

            auto const brokerSle = env.le(broker.brokerKeylet());
            BEAST_EXPECT(brokerSle);
            auto const loanSequence = brokerSle ? brokerSle->at(sfLoanSequence) : 0;
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

            env(set(borrower, broker.brokerID, principalRequested),
                Sig(sfCounterpartySignature, lender),
                kInterestRate(TenthBips32{1}),
                kPaymentTotal(2),
                kPaymentInterval(400),
                Fee(env.current()->fees().base * 2),
                Ter(expectedTer));
            env.close();

            Result r;
            r.ter = env.ter();
            if (auto const loanSle = env.le(loanKeylet))
            {
                r.created = true;
                r.loanScale = loanSle->at(sfLoanScale);
                r.principal = loanSle->at(sfPrincipalOutstanding);
                r.totalValue = loanSle->at(sfTotalValueOutstanding);
                r.managementFee = loanSle->at(sfManagementFeeOutstanding);
                r.periodicPayment = loanSle->at(sfPeriodicPayment);
            }
            return r;
        };

        Result const fixed = runScenario(all_, tesSUCCESS);
        Result const legacy = runScenario(all_ - fixCleanup3_2_0, tecPRECISION_LOSS);

        // Without the amendment, the catastrophically-cancelling closed-form
        // payment factor produces a degenerate amortization that fails
        // checkLoanGuards: the LoanSet is rejected with tecPRECISION_LOSS and no
        // loan is created.
        BEAST_EXPECT(legacy.ter == tecPRECISION_LOSS);
        BEAST_EXPECT(!legacy.created);

        // With the amendment the stable series expansion produces a valid loan
        // at loanScale -10.
        BEAST_EXPECT(fixed.ter == tesSUCCESS);
        BEAST_EXPECT(fixed.created);
        BEAST_EXPECT(fixed.loanScale == -10);
        BEAST_EXPECT(fixed.principal == principalRequested);
        BEAST_EXPECT((fixed.totalValue == Number{10000000001903, -10}));
        BEAST_EXPECT(fixed.managementFee == beast::kZero);

        // Periodic payment from the numerically-stable series expansion, and the
        // scheduled total (2 * periodicPayment) which exceeds the 1000 principal
        // — no economic underpayment / yield theft.
        BEAST_EXPECT((fixed.periodicPayment == Number{5000000000951293762, -16}));
        BEAST_EXPECT((fixed.periodicPayment * 2 == Number{1000000000190258752, -15}));
        BEAST_EXPECT(fixed.periodicPayment * 2 > principalRequested);
    }

    void
    testLoanNextPaymentDueDateOverflow(FeatureBitset features)
    {
        // For FIND-013
        testcase << "Prevent nextPaymentDueDate overflow";

        using namespace jtx;
        using namespace std::chrono_literals;
        using namespace lending;
        Env env{*this, features};

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        PrettyAsset const iouAsset =
            createFundedIouAsset(env, issuer, lender, borrower, 100'000'000, 10'000'000);

        BrokerParameters const brokerParams{.debtMax = Number{0}, .coverRateMin = TenthBips32{1}};
        BrokerInfo broker{createVaultAndBroker(env, iouAsset, lender, brokerParams)};

        using namespace loan;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);

        using TimeType = decltype(sfNextPaymentDueDate)::type::value_type;
        static_assert(std::is_same_v<TimeType, std::uint32_t>);
        constexpr TimeType kMaxTime = std::numeric_limits<TimeType>::max();
        static_assert(kMaxTime == 4'294'967'295);

        auto const baseJson = [&] {
            auto createJson = env.json(
                set(borrower, broker.brokerID, Number{55524'81, -2}),
                Fee(loanSetFee),
                kClosePaymentFee(0),
                kGracePeriod(LoanSet::kDefaultGracePeriod),
                kInterestRate(TenthBips32(12833)),
                kLateInterestRate(TenthBips32(77048)),
                kLatePaymentFee(0),
                kLoanOriginationFee(218),
                Json(sfCounterpartySignature, json::ValueType::Object));

            createJson.removeMember(sfSequence.getJsonName());

            return createJson;
        }();

        auto const baseFee = env.current()->fees().base;

        auto parentCloseTime = [&] {
            return env.current()->parentCloseTime().time_since_epoch().count();
        };
        auto const maxLoanTime = [&] {
            auto const startDate = parentCloseTime();

            BEAST_EXPECT(startDate >= 50);

            return kMaxTime - startDate;
        };
        // With fixLendingProtocolV1_2 a loan starts at the parent ledger's close time, in the
        // open ledger and when the ledger closes. Before the fix the closed ledger uses its own
        // close time, which is later, so a loan can fit in the open ledger and not at close.
        bool const fixEnabled = features[fixLendingProtocolV1_2];
        auto const closeStartDate = [&] {
            return fixEnabled ? parentCloseTime() : ((parentCloseTime() / 10) + 1) * 10;
        };

        {
            // straight-up overflow: interval
            auto const interval = maxLoanTime() + 1;
            auto const total = 1;
            auto const createJson =
                env.json(baseJson, kPaymentInterval(interval), kPaymentTotal(total));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // straight-up overflow: total
            // min interval is 60
            auto const interval = 60;
            auto const total = maxLoanTime() + 1;
            auto const createJson =
                env.json(baseJson, kPaymentInterval(interval), kPaymentTotal(total));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // straight-up overflow: grace period
            // min interval is 60
            auto const interval = maxLoanTime() + 1;
            auto const total = 1;
            auto const grace = interval;
            auto const createJson = env.json(
                baseJson, kPaymentInterval(interval), kPaymentTotal(total), kGracePeriod(grace));

            // The grace period can't be larger than the interval.
            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // Overflow with multiplication of a few large intervals
            auto const interval = 1'000'000'000;
            auto const total = 10;
            auto const createJson =
                env.json(baseJson, kPaymentInterval(interval), kPaymentTotal(total));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // Overflow with multiplication of many small payments
            // min interval is 60
            auto const interval = 60;
            auto const total = 1'000'000'000;
            auto const createJson =
                env.json(baseJson, kPaymentInterval(interval), kPaymentTotal(total));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // Overflow with an absurdly large grace period
            // min interval is 60
            auto const total = 60;
            auto const interval = (maxLoanTime() - total) / total;
            auto const grace = interval;
            auto const createJson = env.json(
                baseJson, kPaymentInterval(interval), kPaymentTotal(total), kGracePeriod(grace));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tecKILLED));
            env.close();
        }
        {
            // Before the fix the start date when the ledger is closed will be larger
            auto const keylet = nextLoanKeylet(env, broker);

            auto const grace = 100;
            auto const interval = maxLoanTime() - grace;
            auto const total = 1;
            auto const createJson = env.json(
                baseJson, kPaymentInterval(interval), kPaymentTotal(total), kGracePeriod(grace));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tesSUCCESS));
            env.close();

            // Before the fix the transaction is killed in the closed ledger. With it the
            // closed ledger agrees with the open ledger.
            auto const meta = env.meta();
            if (BEAST_EXPECT(meta))
            {
                BEAST_EXPECT(
                    TER::fromInt(meta->at(sfTransactionResult)) ==
                    (fixEnabled ? TER{tesSUCCESS} : TER{tecKILLED}));
            }

            // The loan exists only if the transaction succeeded
            auto const loanSle = env.le(keylet);
            BEAST_EXPECT(static_cast<bool>(loanSle) == fixEnabled);
            if (fixEnabled && loanSle)
                BEAST_EXPECT(loanSle->at(sfNextPaymentDueDate) == kMaxTime - grace);
        }
        {
            // Start date when the ledger is closed will be larger
            auto const keylet = nextLoanKeylet(env, broker);

            auto const grace = 5'000;
            auto const interval = kMaxTime - closeStartDate() - grace;
            auto const total = 1;
            auto const createJson = env.json(
                baseJson, kPaymentInterval(interval), kPaymentTotal(total), kGracePeriod(grace));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tesSUCCESS));
            env.close();

            // The transaction succeeds in the closed ledger
            auto const meta = env.meta();
            if (BEAST_EXPECT(meta))
            {
                BEAST_EXPECT(meta->at(sfTransactionResult) == tesSUCCESS);
            }

            // This loan exists
            auto const afterState = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(afterState.nextPaymentDate == kMaxTime - grace);
            BEAST_EXPECT(afterState.previousPaymentDate == 0);
            BEAST_EXPECT(afterState.paymentRemaining == 1);
        }

        {
            // Ensure the borrower has funds to pay back the loan
            env(pay(issuer, borrower, iouAsset(Number{1'055'524'81, -2})));

            // Start date when the ledger is closed will be larger
            auto const startDate = closeStartDate();
            auto const grace = 5'000;
            auto const maxLoanTime = kMaxTime - startDate - grace;
            auto const total = [&] {
                if (maxLoanTime % 5 == 0)
                    return 5;
                if (maxLoanTime % 3 == 0)
                    return 3;
                if (maxLoanTime % 2 == 0)
                    return 2;
                return 0;
            }();
            if (!BEAST_EXPECT(total != 0))
                return;

            auto const brokerState = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(brokerState))
                return;
            // Intentionally shadow the outer values
            auto const loanSequence = brokerState->at(sfLoanSequence);
            auto const keylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

            auto const interval = maxLoanTime / total;
            auto const createJson = env.json(
                baseJson, kPaymentInterval(interval), kPaymentTotal(total), kGracePeriod(grace));

            env(createJson, Sig(sfCounterpartySignature, lender), Ter(tesSUCCESS));
            env.close();

            // This loan exists
            auto const beforeState = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(beforeState.nextPaymentDate == startDate + interval);
            BEAST_EXPECT(beforeState.previousPaymentDate == 0);
            BEAST_EXPECT(beforeState.paymentRemaining == total);
            BEAST_EXPECT(beforeState.periodicPayment > 0);

            // pay all but the last payment
            {
                NumberRoundModeGuard const mg{Number::RoundingMode::Upward};
                Number const payment = beforeState.periodicPayment * (total - 1);
                XRPAmount const payFee{baseFee * ((total - 1) / kLoanPaymentsPerFeeIncrement + 1)};
                STAmount const paymentAmount =
                    roundToScale(STAmount{broker.asset, payment}, beforeState.loanScale);
                auto const loanPayTx =
                    env.json(pay(borrower, keylet.key, paymentAmount), Fee(payFee));
                env(loanPayTx, Ter(tesSUCCESS));
                env.close();
            }

            // The loan is on the last payment
            auto const afterState = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(afterState.paymentRemaining == 1);
            BEAST_EXPECT(afterState.nextPaymentDate == kMaxTime - grace);
            BEAST_EXPECT(afterState.previousPaymentDate == kMaxTime - grace - interval);
        }
    }

    // Which pseudo-account is left holding an unauthorized trust line when the
    // repayment lands.
    enum class UnauthorizedPayee {
        // The vault's own line, as VaultCreate leaves it.
        Vault,
        // Same vault, but the issuer authorized the line by hand first.
        VaultAuthorized,
        // Vault line authorized, broker owner unable to take the fee, so the
        // fee goes to the loan broker's pseudo-account instead.
        Broker,
    };

    // A vault holding an IOU whose issuer requires authorization ends up with
    // its own trust line unauthorized: VaultCreate opens the line without the
    // auth flag, and the pseudo-account has no key to sign a TrustSet for
    // itself. Neither deposits nor loan origination look at that line, so the
    // vault appears to work right up to the first repayment, which is the only
    // step that has to credit the vault back.
    //
    // The loan broker's pseudo-account has the same defect for the same reason,
    // and LoanPay reaches it whenever the broker owner cannot take the fee.
    //
    // The issuer can still repair either line by hand, because TrustSet accepts
    // a line that already exists even when its owner is a pseudo-account.
    void
    testRepayIntoUnauthorizedVault()
    {
        using namespace jtx;

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        auto const runTestCases = [&](FeatureBitset features, UnauthorizedPayee payee) {
            bool const pseudoExempt = features[fixCleanup3_4_0];
            // With the vault's line repaired by the issuer, the only remaining
            // unauthorized payee is the broker's pseudo-account.
            bool const expectSuccess = pseudoExempt || payee == UnauthorizedPayee::VaultAuthorized;

            auto const payeeLabel = [payee] -> char const* {
                switch (payee)
                {
                    case UnauthorizedPayee::Vault:
                        return "vault";
                    case UnauthorizedPayee::VaultAuthorized:
                        return "vault authorized by the issuer";
                    case UnauthorizedPayee::Broker:
                        return "loan broker";
                }
                return "";  // LCOV_EXCL_LINE
            }();

            testcase << "LoanPay crediting an unauthorized " << payeeLabel << ": pseudo-account "
                     << (pseudoExempt ? "exempt" : "not exempt");

            Env env{*this, features};

            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env.close();

            env(fset(issuer, asfRequireAuth));
            env.close();

            PrettyAsset const asset = issuer[iouCurrency_];
            env(trust(lender, asset(100'000'000)));
            env(trust(borrower, asset(100'000'000)));
            env.close();

            // Authorize the two participants. Nothing asks the issuer to also
            // authorize the vault, which is the whole point of this test.
            env(trust(issuer, asset(0), lender, tfSetfAuth));
            env(trust(issuer, asset(0), borrower, tfSetfAuth));
            env.close();

            env(pay(issuer, lender, asset(10'000'000)));
            env(pay(issuer, borrower, asset(10'000)));
            env.close();

            // Creating the vault and funding it with deposits succeeds even
            // though the vault cannot be authorized to hold the asset.
            BrokerInfo const broker{createVaultAndBroker(env, asset, lender)};

            auto const vaultSle = env.le(broker.vaultKeylet());
            auto const brokerSle = env.le(broker.brokerKeylet());
            if (!BEAST_EXPECT(vaultSle && brokerSle))
                return;

            Account const vaultPseudo{"vault pseudo-account", vaultSle->at(sfAccount)};
            Account const brokerPseudo{"broker pseudo-account", brokerSle->at(sfAccount)};

            auto const lineIsAuthorized = [&](Account const& holder) -> bool {
                auto const line = env.le(keylet::trustLine(holder, asset.raw().get<Issue>()));
                if (!BEAST_EXPECT(line))
                    return false;
                return line->isFlag(holder.id() > issuer.id() ? lsfLowAuth : lsfHighAuth);
            };

            BEAST_EXPECT(!lineIsAuthorized(vaultPseudo));
            BEAST_EXPECT(!lineIsAuthorized(brokerPseudo));

            if (payee != UnauthorizedPayee::Vault)
            {
                env(trust(issuer, asset(0), vaultPseudo, tfSetfAuth));
                env.close();
                BEAST_EXPECT(lineIsAuthorized(vaultPseudo));
            }

            using namespace loan;

            // The service fee guarantees the broker is owed something on the
            // first payment, so the broker leg of the transfer is exercised.
            Number const serviceFee = asset(2).value();
            auto const loanKeylet = nextLoanKeylet(env, broker);
            env(set(borrower, broker.brokerID, asset(1'000).value()),
                Sig(sfCounterpartySignature, lender),
                kLoanServiceFee(serviceFee),
                kInterestRate(percentageToTenthBips(12)),
                kPaymentTotal(12),
                kPaymentInterval(600),
                Fee(env.current()->fees().base * 2));
            env.close();

            // Paying the principal out of the vault never needed authorization.
            BEAST_EXPECT(env.le(loanKeylet));

            if (payee == UnauthorizedPayee::Broker)
            {
                // A deep-frozen owner cannot take the fee, so LoanPay pays it
                // into the broker's pseudo-account instead.
                env(trust(issuer, asset(0), lender, tfSetFreeze | tfSetDeepFreeze));
                env.close();
            }

            auto const state = getCurrentState(env, broker, loanKeylet);
            STAmount const payment{
                broker.asset,
                roundPeriodicPayment(
                    broker.asset, state.periodicPayment + serviceFee, state.loanScale)};

            // Repayment turns an outstanding loan back into cash the vault can
            // lend again, so AssetsAvailable is what moves. AssetsTotal already
            // counted the loan.
            auto const assetsAvailable = [&] -> Number {
                auto const sle = env.le(broker.vaultKeylet());
                if (!BEAST_EXPECT(sle))
                    return Number{};
                return sle->at(sfAssetsAvailable);
            };

            auto const borrowerBefore = env.balance(borrower, asset).number();
            auto const vaultBefore = env.balance(vaultPseudo, asset).number();
            auto const brokerBefore = env.balance(brokerPseudo, asset).number();
            auto const assetsAvailableBefore = assetsAvailable();

            env(pay(borrower, loanKeylet.key, payment),
                Ter(expectSuccess ? TER{tesSUCCESS} : TER{tecNO_AUTH}));
            env.close();

            if (expectSuccess)
            {
                BEAST_EXPECT(env.balance(borrower, asset).number() < borrowerBefore);
                BEAST_EXPECT(env.balance(vaultPseudo, asset).number() > vaultBefore);
                BEAST_EXPECT(assetsAvailable() > assetsAvailableBefore);
                // Confirms the broker variant really did route the fee to the
                // pseudo-account rather than to the owner.
                BEAST_EXPECT(
                    (env.balance(brokerPseudo, asset).number() > brokerBefore) ==
                    (payee == UnauthorizedPayee::Broker));

                // The payee is skipped by the check, not authorized by it: the line that just
                // took the credit is still missing its auth flag.
                if (payee == UnauthorizedPayee::Vault)
                    BEAST_EXPECT(!lineIsAuthorized(vaultPseudo));
                if (payee == UnauthorizedPayee::Broker)
                    BEAST_EXPECT(!lineIsAuthorized(brokerPseudo));
            }
            else
            {
                // A rejected repayment must leave every balance untouched.
                BEAST_EXPECT(env.balance(borrower, asset).number() == borrowerBefore);
                BEAST_EXPECT(env.balance(vaultPseudo, asset).number() == vaultBefore);
                BEAST_EXPECT(env.balance(brokerPseudo, asset).number() == brokerBefore);
                BEAST_EXPECT(assetsAvailable() == assetsAvailableBefore);
            }
        };

        for (auto const& features : {all_, all_ - fixCleanup3_4_0})
        {
            runTestCases(features, UnauthorizedPayee::Vault);
            runTestCases(features, UnauthorizedPayee::VaultAuthorized);
            runTestCases(features, UnauthorizedPayee::Broker);
        }
    }

    void
    testLoanPayFundsConservedPayeeBelowReserve(FeatureBitset features)
    {
        // Regression test: LoanPay::doApply's fund-conservation check used to
        // read XRP balances via accountHolds(..., SpendableHandling::
        // FullBalance), which for XRP always defers to xrpLiquid (balance
        // minus reserve, clamped at zero). When the broker fee landed on a
        // payee sitting below its own reserve, that payee's clamped balance
        // stayed zero and the fee vanished from the conservation sum,
        // tripping "funds are conserved (with rounding)".
        testcase("LoanPay funds conserved: broker fee payee below reserve");

        using namespace jtx;

        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        // Broker defaults match the fuzz workload: ManagementFeeRate = 100
        // tenth-bips. The service fee guarantees feePaid > 0 on the first
        // regular payment.
        BrokerParameters const brokerParams;
        Number const serviceFeeValue{2};
        LoanParameters const loanParams{
            .account = borrower,
            .counter = lender,
            .principalRequest = 1000,
            .serviceFee = serviceFeeValue,
            .interest = TenthBips32{percentageToTenthBips(12)},
            .payTotal = 12,
            .payInterval = 3600,
        };

        auto const loanOpt =
            createLoan(env, AssetType::XRP, brokerParams, loanParams, issuer, lender, borrower);
        if (BEAST_EXPECT(loanOpt); !loanOpt.has_value())
            return;
        auto const& [broker, loanKeylet, brokerPseudo] = *loanOpt;

        auto const vaultPseudo = [&] {
            auto const vaultSle = env.le(keylet::vault(broker.vaultID));
            if (!BEAST_EXPECT(vaultSle))
                return AccountID{};
            return vaultSle->at(sfAccount);
        }();

        // Raw AccountRoot balance, matching LoanPay::doApply's conservation
        // check (not the reserve-clamped accountHolds()/xrpLiquid() value).
        auto const rawBalance = [&](AccountID const& id) -> STAmount {
            auto const sle = env.le(keylet::account(id));
            if (!BEAST_EXPECT(sle))
                return STAmount{};
            return sle->getFieldAmount(sfBalance);
        };
        auto const lenderReserve = [&] {
            return env.current()->fees().accountReserve(ownerCount(env, lender), 1);
        };

        STAmount const baseFee{env.current()->fees().base};

        // Park the lender (broker owner, fee payee) exactly at its reserve,
        // then burn part of the reserve with an oversized transaction fee.
        // Fees are exempt from the reserve check, so the balance ends up
        // below the reserve.
        env(pay(lender, issuer, rawBalance(lender.id()) - lenderReserve() - baseFee));
        env(noop(lender), Fee(XRP(100)));
        env.close();
        BEAST_EXPECT(env.balance(lender) < lenderReserve());

        // First regular payment, exactly the amount due.
        auto const state = getCurrentState(env, broker, loanKeylet);
        STAmount const serviceFee = broker.asset(serviceFeeValue);
        STAmount const roundedPeriodicPayment{
            broker.asset,
            roundPeriodicPayment(broker.asset, state.periodicPayment, state.loanScale)};
        STAmount const totalDue = roundToScale(
            roundedPeriodicPayment + serviceFee, state.loanScale, Number::RoundingMode::Upward);

        auto const borrowerBefore = rawBalance(borrower.id());
        auto const vaultBefore = rawBalance(vaultPseudo);
        auto const lenderBefore = rawBalance(lender.id());

        // Before the fix, this aborted inside LoanPay::doApply on
        // XRPL_ASSERT_PARTS(goodRounding, "xrpl::LoanPay::doApply", "funds
        // are conserved (with rounding)").
        env(loan::pay(borrower, loanKeylet.key, totalDue));
        env.close();

        auto const borrowerAfter = rawBalance(borrower.id());
        auto const vaultAfter = rawBalance(vaultPseudo);
        auto const lenderAfter = rawBalance(lender.id());

        // The broker fee reached the lender's AccountRoot, even though the
        // lender's balance remains below its reserve.
        BEAST_EXPECT(lenderAfter > lenderBefore);
        BEAST_EXPECT(lenderAfter < lenderReserve());

        // Total funds conserved across the payer, vault, and fee payee.
        BEAST_EXPECT(
            borrowerBefore - baseFee + vaultBefore + lenderBefore ==
            borrowerAfter + vaultAfter + lenderAfter);
    }

    // Env::close() cannot land the ledger's parentCloseTime on an arbitrary
    // instant: it always rounds the requested time forward to the next
    // close-time-resolution boundary (see Env::close() and
    // roundCloseTime()/effCloseTime() in LedgerTiming.h), so it can only be
    // used to reach times strictly *after* a given due date, never exactly
    // on it. To pin the exact-boundary behavior of isPaymentLate(), directly
    // overwrite the loan's NextPaymentDueDate so that it matches the
    // *current* (already fixed) parentCloseTime of the open ledger, without
    // closing again. This exercises the same comparison
    // (parentCloseTime vs. NextPaymentDueDate) at the exact boundary that
    // env.close() cannot reliably reach.
    void
    setLoanNextPaymentDueDate(jtx::Env& env, Keylet const& loanKeylet, std::uint32_t dueDate)
    {
        using namespace jtx;
        bool const ok = env.app().getOpenLedger().modify([&](OpenView& view, beast::Journal) {
            auto const sle = view.read(loanKeylet);
            if (!sle)
                return false;
            auto const replacement = std::make_shared<SLE>(*sle);
            (*replacement)[sfNextPaymentDueDate] = dueDate;
            view.rawReplace(replacement);
            return true;
        });
        BEAST_EXPECT(ok);
    }

    // With fixCleanup3_4_0, isPaymentLate() uses a strict (Exclusive)
    // comparison: a payment due exactly "now" is not yet late. A plain
    // (non-late) LoanPay submitted at the exact NextPaymentDueDate instant
    // must therefore succeed, advance the due date by exactly one
    // PaymentInterval, and charge only the regular periodic payment amount
    // (no late interest / late fee).
    void
    testLoanPayAtExactDueDateSucceedsPostAmendment()
    {
        testcase("LoanPay at exact due date succeeds with fixCleanup3_4_0");

        using namespace jtx;
        using namespace loan;

        Env env(*this, all_);
        BEAST_EXPECT(env.enabled(fixCleanup3_4_0));

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};
        auto const broker = createVaultAndBroker(env, asset, lender);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        // Set a large, non-zero late interest rate and late fee so that if
        // the late-payment path were incorrectly taken, the extra charge
        // would be large and easy to detect (far more than any rounding
        // slack in the regular periodic payment amount).
        env(set(borrower, broker.brokerID, asset(1'000).value()),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(12),
            kPaymentInterval(600),
            kLateInterestRate(TenthBips32(percentageToTenthBips(24))),
            kLatePaymentFee(asset(50).value()),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const stateBefore = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateBefore.paymentRemaining == 12);

        STAmount const roundedPeriodicPayment{
            asset, roundPeriodicPayment(asset, stateBefore.periodicPayment, stateBefore.loanScale)};

        // Set NextPaymentDueDate to exactly the current parentCloseTime,
        // without closing the ledger again.
        std::uint32_t const exactDueDate =
            env.current()->parentCloseTime().time_since_epoch().count();
        setLoanNextPaymentDueDate(env, loanKeylet, exactDueDate);

        STAmount const payFee{env.current()->fees().base};
        auto const borrowerBefore = env.balance(borrower, asset).number();

        // A plain payment (no tfLoanLatePayment) for exactly the regular
        // periodic amount must succeed: at this instant the payment is not
        // yet late.
        //
        // Note: deliberately not calling env.close() after this: closing
        // the ledger re-derives the resulting state from the last validated
        // ledger plus the recorded transaction set, which would discard the
        // direct NextPaymentDueDate override made above via rawReplace().
        // Reading state from the still-open ledger (as env.le()/env.balance()
        // do) reflects the transaction as it was actually applied.
        env(pay(borrower, loanKeylet.key, roundedPeriodicPayment), Fee(payFee), Ter(tesSUCCESS));

        auto const borrowerAfter = env.balance(borrower, asset).number();

        // No more than the regular periodic amount (plus the transaction
        // fee) was charged: if the late-payment path had wrongly been
        // taken, the (large, non-zero) late interest and late fee set above
        // would have pushed the charge well past this bound.
        Number const charged = borrowerBefore - borrowerAfter - Number{payFee};
        BEAST_EXPECT(charged > Number{});
        BEAST_EXPECT(charged <= Number{roundedPeriodicPayment});

        auto const stateAfter = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateAfter.paymentRemaining == stateBefore.paymentRemaining - 1);
        BEAST_EXPECT(stateAfter.nextPaymentDate == exactDueDate + stateBefore.paymentInterval);
    }

    // Pins the amendment gate itself (as opposed to
    // testLoanPayAtExactDueDateSucceedsPostAmendment, which pins the
    // comparison operator): without fixCleanup3_4_0, isPaymentLate() keeps
    // using the pre-amendment Inclusive comparison, so a payment due exactly
    // "now" is already considered late, and a plain (non-late) LoanPay is
    // rejected.
    void
    testLoanPayAtExactDueDateFailsPreAmendment()
    {
        testcase("LoanPay at exact due date fails without fixCleanup3_4_0");

        using namespace jtx;
        using namespace loan;

        Env env(*this, all_ - fixCleanup3_4_0);
        BEAST_EXPECT(!env.enabled(fixCleanup3_4_0));

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};
        auto const broker = createVaultAndBroker(env, asset, lender);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, asset(1'000).value()),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(12),
            kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const stateBefore = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateBefore.paymentRemaining == 12);

        STAmount const roundedPeriodicPayment{
            asset, roundPeriodicPayment(asset, stateBefore.periodicPayment, stateBefore.loanScale)};

        // Set NextPaymentDueDate to exactly the current parentCloseTime,
        // without closing the ledger again.
        std::uint32_t const exactDueDate =
            env.current()->parentCloseTime().time_since_epoch().count();
        setLoanNextPaymentDueDate(env, loanKeylet, exactDueDate);

        // Without the amendment, the due date is already considered late at
        // this exact instant, so a plain payment must be rejected.
        //
        // Note: deliberately not calling env.close() after this: closing
        // the ledger re-derives the resulting state from the last validated
        // ledger plus the recorded transaction set, which would discard the
        // direct NextPaymentDueDate override made above via rawReplace().
        // Reading state from the still-open ledger (as env.le() does)
        // reflects the transaction as it was actually applied.
        env(pay(borrower, loanKeylet.key, roundedPeriodicPayment), Ter(tecEXPIRED));

        auto const stateAfter = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateAfter.paymentRemaining == stateBefore.paymentRemaining);
        BEAST_EXPECT(stateAfter.nextPaymentDate == exactDueDate);
    }

    // computeLatePayment() must agree with isPaymentLate() at the exact
    // due-date boundary: once fixCleanup3_4_0 is enabled, a payment due
    // exactly "now" is not yet late, so a tfLoanLatePayment submitted at
    // that same instant must be rejected with tecTOO_SOON rather than being
    // admitted and charged the late interest/fee.
    void
    testLoanLatePaymentAtExactDueDateRejectedPostAmendment()
    {
        testcase("LoanPay(tfLoanLatePayment) at exact due date rejected with fixCleanup3_4_0");

        using namespace jtx;
        using namespace loan;

        Env env(*this, all_);
        BEAST_EXPECT(env.enabled(fixCleanup3_4_0));

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};
        auto const broker = createVaultAndBroker(env, asset, lender);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, asset(1'000).value()),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(12),
            kPaymentInterval(600),
            kLateInterestRate(TenthBips32(percentageToTenthBips(24))),
            kLatePaymentFee(asset(50).value()),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const stateBefore = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateBefore.paymentRemaining == 12);

        // Overpay generously so that, if the late-payment path were
        // incorrectly admitted, funds would not be the limiting factor;
        // we want to isolate the timing check itself.
        STAmount const generousAmount{
            asset,
            roundPeriodicPayment(asset, stateBefore.periodicPayment, stateBefore.loanScale) * 2};

        // Set NextPaymentDueDate to exactly the current parentCloseTime,
        // without closing the ledger again.
        std::uint32_t const exactDueDate =
            env.current()->parentCloseTime().time_since_epoch().count();
        setLoanNextPaymentDueDate(env, loanKeylet, exactDueDate);

        // At this exact instant the loan is not yet late (Exclusive
        // comparison), so even an explicit late payment must be rejected
        // as premature, matching the plain-payment path.
        //
        // Note: deliberately not calling env.close() after this, for the
        // same reason given in testLoanPayAtExactDueDateSucceedsPostAmendment
        // above: closing would discard the direct NextPaymentDueDate
        // override made via rawReplace().
        env(pay(borrower, loanKeylet.key, generousAmount, tfLoanLatePayment), Ter(tecTOO_SOON));

        auto const stateAfter = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateAfter.paymentRemaining == stateBefore.paymentRemaining);
        BEAST_EXPECT(stateAfter.nextPaymentDate == exactDueDate);
    }

    // calculateBaseFee must use isPaymentLate(), not a raw inclusive
    // hasExpired(): once fixCleanup3_4_0 is enabled, a plain catch-up at
    // exactly NextPaymentDueDate succeeds and can process many payments, so
    // the fee has to scale with that work. Charging a single base fee here
    // would disagree with apply (and with the fixCleanup3_1_3 cap).
    void
    testLoanPayCatchUpFeeAtExactDueDatePostAmendment()
    {
        testcase("LoanPay catch-up fee at exact due date with fixCleanup3_4_0");

        using namespace jtx;
        using namespace loan;
        using namespace lending;

        Env env(*this, all_);
        BEAST_EXPECT(env.enabled(fixCleanup3_4_0));

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};
        auto const broker = createVaultAndBroker(env, asset, lender);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, asset(10'000).value()),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(50),
            kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const stateBefore = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateBefore.paymentRemaining == 50);
        BEAST_EXPECT(stateBefore.paymentRemaining > kLoanPaymentsPerFeeIncrement);

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        Number const regularPayment =
            roundPeriodicPayment(asset, stateBefore.periodicPayment, stateBefore.loanScale) +
            loanSle->at(sfLoanServiceFee);
        int const payCount = kLoanPaymentsPerFeeIncrement * 4;
        STAmount const catchUp{asset, regularPayment * payCount};
        XRPAmount const baseFee = env.current()->fees().base;
        XRPAmount const escalatedFee{baseFee * (payCount / kLoanPaymentsPerFeeIncrement)};

        std::uint32_t const exactDueDate =
            env.current()->parentCloseTime().time_since_epoch().count();
        setLoanNextPaymentDueDate(env, loanKeylet, exactDueDate);

        // Under-fee: apply would process `payCount` payments, so a single
        // base fee is not enough.
        env(pay(borrower, loanKeylet.key, catchUp), Fee(baseFee), Ter(telINSUF_FEE_P));

        // Same catch-up with the scaled fee must succeed at this instant.
        // Do not env.close() after the SLE override (see
        // testLoanPayAtExactDueDateSucceedsPostAmendment).
        env(pay(borrower, loanKeylet.key, catchUp), Fee(escalatedFee), Ter(tesSUCCESS));

        auto const stateAfter = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateAfter.paymentRemaining == stateBefore.paymentRemaining - payCount);
    }

    // Without the amendment, inclusive hasExpired still treats the exact
    // due-date instant as late, so calculateBaseFee correctly charges a
    // single base fee and apply rejects a plain LoanPay with tecEXPIRED.
    void
    testLoanPayCatchUpFeeAtExactDueDatePreAmendment()
    {
        testcase("LoanPay catch-up fee at exact due date without fixCleanup3_4_0");

        using namespace jtx;
        using namespace loan;
        using namespace lending;

        Env env(*this, all_ - fixCleanup3_4_0);
        BEAST_EXPECT(!env.enabled(fixCleanup3_4_0));

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};
        auto const broker = createVaultAndBroker(env, asset, lender);

        auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, asset(10'000).value()),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(50),
            kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const stateBefore = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateBefore.paymentRemaining == 50);

        auto const loanSle = env.le(loanKeylet);
        if (!BEAST_EXPECT(loanSle))
            return;
        Number const regularPayment =
            roundPeriodicPayment(asset, stateBefore.periodicPayment, stateBefore.loanScale) +
            loanSle->at(sfLoanServiceFee);
        int const payCount = kLoanPaymentsPerFeeIncrement * 4;
        STAmount const catchUp{asset, regularPayment * payCount};
        XRPAmount const baseFee = env.current()->fees().base;

        std::uint32_t const exactDueDate =
            env.current()->parentCloseTime().time_since_epoch().count();
        setLoanNextPaymentDueDate(env, loanKeylet, exactDueDate);

        env(pay(borrower, loanKeylet.key, catchUp), Fee(baseFee), Ter(tecEXPIRED));

        auto const stateAfter = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(stateAfter.paymentRemaining == stateBefore.paymentRemaining);
        BEAST_EXPECT(stateAfter.nextPaymentDate == exactDueDate);
    }

    // LoanPay does not call canAddHolding. addEmptyHolding recreates the
    // broker-owner holding when the borrower is also the broker owner. After
    // fixCleanup3_4_0 an existing line is a no-op even if DefaultRipple is
    // off; pre-fix that path dies with tecINTERNAL.
    void
    testLoanPaySelfBrokerExistingLineDefaultRipple()
    {
        using namespace jtx;
        using namespace loan;

        auto const run = [this](FeatureBitset features, TER expected) {
            testcase(
                std::string(
                    "LoanPay broker-owner borrower existing line after "
                    "issuer clears asfDefaultRipple (") +
                (features[fixCleanup3_4_0] ? "post" : "pre") + "-fixCleanup3_4_0)");

            Env env(*this, features);
            Account const issuer{"issuer"};
            Account const alice{"alice"};

            env.fund(XRP(10'000), issuer, alice);
            env.close();
            env(fset(issuer, asfDefaultRipple));
            env.close();

            PrettyAsset const usd{issuer["USD"]};
            env(trust(alice, usd(10'000'000)));
            env.close();
            env(pay(issuer, alice, usd(2'000'000)));
            env.close();

            auto const broker = createVaultAndBroker(env, usd, alice);
            auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(brokerSle))
                return;
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

            Number const serviceFee = usd(2).value();
            env(set(alice, broker.brokerID, usd(1'000).value()),
                Sig(sfCounterpartySignature, alice),
                kLoanServiceFee(serviceFee),
                Fee(env.current()->fees().base * 2));
            env.close();

            env(fclear(issuer, asfDefaultRipple));
            env.close();
            BEAST_EXPECT(env.le(keylet::trustLine(alice.id(), usd.raw().get<Issue>())));

            auto const state = getCurrentState(env, broker, loanKeylet);
            STAmount const payment{
                usd,
                roundPeriodicPayment(usd, state.periodicPayment + serviceFee, state.loanScale)};

            env(pay(alice, loanKeylet.key, payment), Ter(expected));
            env.close();
        };

        run(all_ - fixCleanup3_4_0, tecINTERNAL);
        run(all_, tesSUCCESS);
    }

    void
    testFixedPrecisionScheduledPayment()
    {
        testcase("FixedPrecision scheduled LoanPay accounting");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{10'000'000};
        Number const lenderAmount{2'000'000};
        Number const borrowerAmount{100};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        TenthBips16 const managementFeeRate{100};
        brokerParams.managementFeeRate = managementFeeRate;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);
        Number const principal{1'000};
        std::uint32_t const interestRatePercent = 12;
        auto const loanKeylet = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(principal).value(),
            {.paymentTotal = 3, .paymentInterval = 24 * 60 * 60},
            kInterestRate(percentageToTenthBips(interestRatePercent)));

        auto const state = getCurrentState(env, broker, loanKeylet);
        STAmount const payment{
            asset, roundPeriodicPayment(asset, state.periodicPayment, state.loanScale)};

        auto const vaultBefore = env.le(broker.vaultKeylet());
        auto const brokerBefore = env.le(broker.brokerKeylet());
        auto const loanBefore = env.le(loanKeylet);
        if (!BEAST_EXPECT(vaultBefore && brokerBefore && loanBefore))
            return;

        Number const assetsAvailableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
        Number const yieldBefore = vaultBefore->at(sfYieldUnrealized);
        Number const debtBefore = brokerBefore->at(sfDebtTotal);
        Number const principalBefore = loanBefore->at(sfPrincipalOutstanding);
        Number const managementFeeBefore = loanBefore->at(sfManagementFeeOutstanding);
        Number const scheduledInterestBefore = scheduledInterest(loanBefore);
        Number const lenderBalanceBefore = env.balance(lender, asset).number();
        BEAST_EXPECT(managementFeeBefore > beast::kZero);

        env(pay(borrower, loanKeylet.key, payment));
        env.close();

        auto const vaultAfter = env.le(broker.vaultKeylet());
        auto const brokerAfter = env.le(broker.brokerKeylet());
        auto const loanAfter = env.le(loanKeylet);
        if (!BEAST_EXPECT(vaultAfter && brokerAfter && loanAfter))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, {loanKeylet}, "after scheduled payment");

        Number const principalPaid = principalBefore - loanAfter->at(sfPrincipalOutstanding);
        Number const credit = vaultAfter->at(sfAssetsAvailable) - assetsAvailableBefore;
        Number const managementFeeAfter = loanAfter->at(sfManagementFeeOutstanding);
        Number const scheduledInterestAfter = scheduledInterest(loanAfter);
        Number const interestPaid = scheduledInterestBefore - scheduledInterestAfter;
        Number const expectedAssetsTotal = [&] {
            NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
            return Number{STAmount{asset, assetsTotalBefore + interestPaid}};
        }();
        Number const interestActual = expectedAssetsTotal - assetsTotalBefore;

        BEAST_EXPECT(brokerAfter->at(sfDebtTotal) == debtBefore - principalPaid);
        BEAST_EXPECTS(
            vaultAfter->at(sfAssetsTotal) == expectedAssetsTotal,
            "AssetsTotal expected " + to_string(expectedAssetsTotal) + ", got " +
                to_string(vaultAfter->at(sfAssetsTotal)));
        BEAST_EXPECT(expectedAssetsTotal == assetsTotalBefore + interestPaid);
        BEAST_EXPECT(credit == principalPaid + interestActual);
        BEAST_EXPECT(
            env.balance(lender, asset).number() - lenderBalanceBefore ==
            managementFeeBefore - managementFeeAfter);
        BEAST_EXPECT(
            vaultAfter->at(sfYieldUnrealized) ==
            yieldBefore + scheduledInterestAfter - scheduledInterestBefore);
        BEAST_EXPECTS(
            vaultAfter->at(sfAssetsTotal) + vaultAfter->at(sfYieldUnrealized) ==
                assetsTotalBefore + yieldBefore,
            "capacity before " + to_string(assetsTotalBefore + yieldBefore) + ", after " +
                to_string(vaultAfter->at(sfAssetsTotal) + vaultAfter->at(sfYieldUnrealized)));

        BEAST_EXPECT(scheduledInterestAfter > beast::kZero);
        BEAST_EXPECT(vaultAfter->at(sfYieldUnrealized) > beast::kZero);

        Number const fullPaymentMaximum = env.balance(borrower, asset).number();
        env(pay(borrower, loanKeylet.key, asset(fullPaymentMaximum), tfLoanFullPayment));
        env.close();

        auto const vaultAfterFull = env.le(broker.vaultKeylet());
        auto const loanAfterFull = env.le(loanKeylet);
        if (!BEAST_EXPECT(vaultAfterFull && loanAfterFull))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, {loanKeylet}, "after full payment");
        BEAST_EXPECT(loanAfterFull->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanAfterFull->at(sfTotalValueOutstanding) == beast::kZero);
        BEAST_EXPECT(loanAfterFull->at(sfPrincipalOutstanding) == beast::kZero);
        BEAST_EXPECT(loanAfterFull->at(sfManagementFeeOutstanding) == beast::kZero);
        BEAST_EXPECT(vaultAfterFull->at(sfYieldUnrealized) == beast::kZero);
    }

    void
    testFixedPrecisionRedirectedFeeRounding()
    {
        testcase("FixedPrecision redirected fee rounds at posterior cover scale");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{2, 10};
        Number const lenderAmount{1, 10};
        Number const borrowerAmount{2, 9};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        brokerParams.coverDeposit = 0;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        // Optional cover can fill the Open zone at P=6. The first redirected
        // fee below is mandatory growth and takes CoverAvailable into the
        // coarsened state.
        Number const coverDepositAmount{9, 9};
        env(loan_broker::coverDeposit(lender, broker.brokerID, asset(coverDepositAmount)));
        env.close();

        Number const loanPrincipal{1'000};
        auto const makeLoan = [&](Number const& serviceFee) {
            return originateLoan(
                env,
                broker,
                borrower,
                lender,
                asset(loanPrincipal).value(),
                {.paymentTotal = 2, .paymentInterval = 24 * 60 * 60},
                kLoanServiceFee(serviceFee));
        };
        auto const payOnce = [&](Keylet const& loanKeylet, Number const& serviceFee) {
            auto const state = getCurrentState(env, broker, loanKeylet);
            STAmount const payment{
                asset,
                roundPeriodicPayment(asset, state.periodicPayment + serviceFee, state.loanScale)};
            env(pay(borrower, loanKeylet.key, payment));
            env.close();
        };

        Number const coarseningFee{1, 9};
        auto const firstLoan = makeLoan(coarseningFee);
        Number const roundedFeeRaw{17, -6};
        auto const roundedFeeLoan = makeLoan(roundedFeeRaw);
        Number const dustFee{1, -6};
        auto const secondLoan = makeLoan(dustFee);
        auto const checkSums = [&](char const* label) {
            checkFixedPrecisionVaultAssetsDeployed(
                *this,
                env,
                broker.vaultKeylet(),
                {},
                {firstLoan, roundedFeeLoan, secondLoan},
                label);
        };

        // A deep-frozen owner cannot receive broker fees, so LoanPay redirects
        // them to the broker pseudo-account and CoverAvailable. Originate all
        // loans first because the freeze also blocks LoanSet.
        env(trust(issuer, asset(0), lender, tfSetFreeze | tfSetDeepFreeze));
        env.close();

        payOnce(firstLoan, coarseningFee);
        checkSums("after firstLoan payment");
        auto const brokerCoarsened = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(brokerCoarsened))
            return;
        Number const coverBeforeDust = brokerCoarsened->at(sfCoverAvailable);
        Number const expectedCoverAfterFirstPayment{1, 10};
        BEAST_EXPECT(coverBeforeDust == expectedCoverAfterFirstPayment);

        payOnce(roundedFeeLoan, roundedFeeRaw);
        checkSums("after roundedFeeLoan payment");
        auto const brokerAfterRoundedFee = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(brokerAfterRoundedFee))
            return;
        Number const roundedFee = brokerAfterRoundedFee->at(sfCoverAvailable) - coverBeforeDust;
        BEAST_EXPECT(roundedFee > beast::kZero);
        BEAST_EXPECT(roundedFee < roundedFeeRaw);

        auto const vaultBeforeDust = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vaultBeforeDust))
            return;
        Number const availableBeforeDust = vaultBeforeDust->at(sfAssetsAvailable);
        Number const borrowerBeforeDust = env.balance(borrower, asset).number();

        payOnce(secondLoan, dustFee);

        auto const brokerAfterDust = env.le(broker.brokerKeylet());
        auto const vaultAfterDust = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(brokerAfterDust && vaultAfterDust))
            return;
        checkSums("after secondLoan (dust) payment");
        BEAST_EXPECT(
            brokerAfterDust->at(sfCoverAvailable) == brokerAfterRoundedFee->at(sfCoverAvailable));
        Number const vaultCredit = vaultAfterDust->at(sfAssetsAvailable) - availableBeforeDust;
        BEAST_EXPECT(borrowerBeforeDust - env.balance(borrower, asset).number() == vaultCredit);
    }

    void
    testRedirectedFeeCoverRounding()
    {
        using namespace jtx;
        using namespace loan;

        // A fee redirected into cover is added to CoverAvailable before the
        // broker's fields are rounded to the asset. A sum past 16 digits must
        // be stored rounded.
        struct Row
        {
            char const* name = nullptr;
            FeatureBitset features;
        };
        Row const rows[] = {
            {
                .name = "Legacy redirected fee is rounded into CoverAvailable",
                .features = all_ - featureLendingProtocolV1_1 - featureLendingProtocolV1_3,
            },
            {
                .name = "CashBasis redirected fee is rounded into CoverAvailable",
                .features = (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_3,
            },
        };
        for (auto const& row : rows)
        {
            testcase(row.name);

            Number const trustLimit{1, 11};
            Number const lenderAmount{5, 10};
            Number const borrowerAmount{2, 9};
            // The Vault is created before fixLendingProtocolV1_2, so it is not FixedPrecision.
            FixedPrecisionIOU f{
                *this,
                row.features - fixLendingProtocolV1_2,
                trustLimit,
                lenderAmount,
                borrowerAmount};
            auto& [env, issuer, lender, borrower, asset] = f;

            BrokerParameters brokerParams;
            brokerParams.coverDeposit = 0;
            auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);
            if (auto const vault = env.le(broker.vaultKeylet()); BEAST_EXPECT(vault))
                BEAST_EXPECT(getVaultVersion(vault) != VaultVersion::FixedPrecision);
            env.enableFeature(fixLendingProtocolV1_2);
            env.close();

            // 16 significant digits, so any smaller fee overflows the mantissa.
            Number const coverDepositAmount{1'234'567'890'123'456, -5};
            env(loan_broker::coverDeposit(lender, broker.brokerID, asset(coverDepositAmount)));
            env.close();

            Number const serviceFee{1, -6};
            auto const loanKeylet = originateLoan(
                env,
                broker,
                borrower,
                lender,
                asset(Number{1'000}).value(),
                {.paymentTotal = 2, .paymentInterval = 24 * 60 * 60},
                kLoanServiceFee(serviceFee));

            // A deep-frozen owner cannot receive broker fees, so LoanPay
            // redirects them into cover.
            env(trust(issuer, asset(0), lender, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            auto const brokerBefore = env.le(broker.brokerKeylet());
            if (!BEAST_EXPECT(brokerBefore))
                return;
            Number const coverBefore = brokerBefore->at(sfCoverAvailable);
            BEAST_EXPECT(coverBefore == coverDepositAmount);

            auto const state = getCurrentState(env, broker, loanKeylet);
            STAmount const payment{
                asset,
                roundPeriodicPayment(asset, state.periodicPayment + serviceFee, state.loanScale)};
            env(pay(borrower, loanKeylet.key, payment));
            env.close();

            auto const brokerAfter = env.le(broker.brokerKeylet());
            if (!BEAST_EXPECT(brokerAfter))
                return;
            Number const coverAfter = brokerAfter->at(sfCoverAvailable);
            // The 17th digit rounds away.
            BEAST_EXPECT(coverAfter == coverBefore);
        }
    }

    void
    testFixedPrecisionCoarsenedPayments()
    {
        testcase("FixedPrecision coarsened LoanPay transfers principal in full");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{3, 10};
        Number const lenderAmount{11, 9};
        Number const borrowerAmount{15, 9};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        Number const vaultDeposit{9, 9};
        Number const debtMax{9, 9};
        brokerParams.vaultDeposit = vaultDeposit;
        brokerParams.debtMax = debtMax;
        brokerParams.coverDeposit = 1'000'000'000;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        LoanShape const shape{.paymentTotal = 2, .paymentInterval = 2 * 365 * 24 * 60 * 60};
        Number const firstLoanPrincipal{7, 9};
        auto const firstLoan =
            originateLoan(env, broker, borrower, lender, firstLoanPrincipal, shape);
        Number const growthLoanPrincipal{1, 9};
        auto const growthLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            growthLoanPrincipal,
            shape,
            kCloseInterestRate(lending::kMaxCloseInterestRate));

        auto const vaultBeforeGrowth = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vaultBeforeGrowth))
            return;
        Number const assetsAvailableBeforeGrowth = vaultBeforeGrowth->at(sfAssetsAvailable);
        Number const assetsTotalBeforeGrowth = vaultBeforeGrowth->at(sfAssetsTotal);
        Number const yieldBeforeGrowth = vaultBeforeGrowth->at(sfYieldUnrealized);

        Number const payoffMaximum{1, 10};
        payOffGrowthLoan(env, broker, borrower, growthLoan, payoffMaximum);

        auto const coarsenedVault = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(coarsenedVault))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this,
            env,
            broker.vaultKeylet(),
            {},
            {firstLoan, growthLoan},
            "after growth payment coarsens vault");
        int const coarsenedScale = getVaultScale(coarsenedVault);
        BEAST_EXPECTS(
            coarsenedScale > getVaultBaseScale(coarsenedVault),
            "expected coarsened scale; base " + std::to_string(getVaultBaseScale(coarsenedVault)) +
                ", live " + std::to_string(coarsenedScale) + ", total " +
                to_string(coarsenedVault->at(sfAssetsTotal)));
        BEAST_EXPECTS(
            coarsenedVault->at(sfAssetsTotal) > assetsTotalBeforeGrowth,
            "AssetsTotal before " + to_string(assetsTotalBeforeGrowth) + ", after " +
                to_string(coarsenedVault->at(sfAssetsTotal)));
        BEAST_EXPECT(coarsenedVault->at(sfYieldUnrealized) == yieldBeforeGrowth);
        Number const vaultCredit =
            coarsenedVault->at(sfAssetsAvailable) - assetsAvailableBeforeGrowth;
        BEAST_EXPECT(isRounded(asset, vaultCredit, coarsenedScale));
        BEAST_EXPECT(isRounded(asset, coarsenedVault->at(sfAssetsTotal), coarsenedScale));
    }

    void
    testFixedPrecisionCoarsenedSingleLoanTerminal()
    {
        testcase("FixedPrecision coarsened LoanPay single-loan terminal remainder");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{3, 10};
        Number const lenderAmount{11, 9};
        Number const borrowerAmount{5, 9};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        Number const vaultDeposit{9, 9};
        Number const debtMax{2, 9};
        brokerParams.vaultDeposit = vaultDeposit;
        brokerParams.debtMax = debtMax;
        brokerParams.coverDeposit = 200'000'000;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        LoanShape const shape{.paymentTotal = 2, .paymentInterval = 2 * 365 * 24 * 60 * 60};
        Number const terminalLoanPrincipal{1'000'000};
        auto const terminalLoan =
            originateLoan(env, broker, borrower, lender, terminalLoanPrincipal, shape);
        Number const growthLoanPrincipal{1, 9};
        auto const growthLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            growthLoanPrincipal,
            shape,
            kCloseInterestRate(lending::kMaxCloseInterestRate));

        Number const payoffMaximum{4, 9};
        payOffGrowthLoan(env, broker, borrower, growthLoan, payoffMaximum);

        auto const vaultBefore = env.le(broker.vaultKeylet());
        auto const brokerBefore = env.le(broker.brokerKeylet());
        auto const loanBefore = env.le(terminalLoan);
        if (!BEAST_EXPECT(vaultBefore && brokerBefore && loanBefore))
            return;
        BEAST_EXPECT(getVaultScale(vaultBefore) > getVaultBaseScale(vaultBefore));
        Number const remaining = loanBefore->at(sfPrincipalOutstanding);
        Number const minFirstPrincipal{1, getVaultBaseScale(vaultBefore) + 2};
        BEAST_EXPECT(remaining >= minFirstPrincipal);
        BEAST_EXPECT(
            vaultBefore->at(sfAssetsTotal) - vaultBefore->at(sfAssetsAvailable) == remaining);

        Number const assetsAvailableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const borrowerBefore = env.balance(borrower, asset).number();
        env(pay(borrower, terminalLoan.key, asset(remaining), tfLoanFullPayment));
        env.close();

        auto const loanAfter = env.le(terminalLoan);
        auto const vaultAfter = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(loanAfter && vaultAfter))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this,
            env,
            broker.vaultKeylet(),
            {},
            {terminalLoan, growthLoan},
            "after terminal payment");
        BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loanAfter->at(sfPrincipalOutstanding) == beast::kZero);

        Number const credit = vaultAfter->at(sfAssetsAvailable) - assetsAvailableBefore;
        BEAST_EXPECT(borrowerBefore - env.balance(borrower, asset).number() == credit);
        BEAST_EXPECT(credit > beast::kZero);
        Number const residual = vaultAfter->at(sfAssetsTotal) - vaultAfter->at(sfAssetsAvailable);
        BEAST_EXPECT(residual == remaining - credit);
        Number const availableCandidate = [&] {
            NumberRoundModeGuard const rg(Number::RoundingMode::Downward);
            return assetsAvailableBefore + remaining;
        }();
        int const availableScale =
            std::max(getVaultBaseScale(vaultAfter), scale(availableCandidate, asset));
        Number const availableUnit{1, availableScale};
        BEAST_EXPECT((residual < availableUnit));
    }

    void
    testFixedPrecisionCoarsenedInterestPayment()
    {
        testcase("FixedPrecision coarsened LoanPay records interest before credit");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{3, 10};
        Number const lenderAmount{1, 10};
        Number const borrowerAmount{5, 9};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        Number const vaultDeposit{85, 8};
        Number const debtMax{2, 9};
        brokerParams.vaultDeposit = vaultDeposit;
        brokerParams.debtMax = debtMax;
        brokerParams.coverDeposit = 200'000'000;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        LoanShape const shape{.paymentTotal = 2, .paymentInterval = 2 * 365 * 24 * 60 * 60};
        Number const targetLoanPrincipal{1'000'000};
        std::uint32_t const interestRatePercent = 12;
        auto const targetLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(targetLoanPrincipal).value(),
            shape,
            kInterestRate(percentageToTenthBips(interestRatePercent)));
        Number const growthLoanPrincipal{15, 8};
        auto const growthLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(growthLoanPrincipal).value(),
            shape,
            kCloseInterestRate(lending::kMaxCloseInterestRate));

        Number const payoffMaximum{4, 9};
        payOffGrowthLoan(env, broker, borrower, growthLoan, payoffMaximum);

        auto const targetBefore = env.le(targetLoan);
        auto const vaultBefore = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(targetBefore && vaultBefore))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, {targetLoan, growthLoan}, "after growth payment");
        BEAST_EXPECT(getVaultScale(vaultBefore) > getVaultBaseScale(vaultBefore));

        Number const principalBefore = targetBefore->at(sfPrincipalOutstanding);
        Number const scheduledBefore = scheduledInterest(targetBefore);
        Number const yieldBefore = vaultBefore->at(sfYieldUnrealized);
        Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
        Number const assetsAvailableBefore = vaultBefore->at(sfAssetsAvailable);
        Number const borrowerBefore = env.balance(borrower, asset).number();

        auto const targetState = getCurrentState(env, broker, targetLoan);
        Number const payment =
            roundPeriodicPayment(asset, targetState.periodicPayment, targetState.loanScale);
        env(pay(borrower, targetLoan.key, asset(payment)));
        env.close();

        auto const targetAfter = env.le(targetLoan);
        auto const vaultAfter = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(targetAfter && vaultAfter))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, {targetLoan, growthLoan}, "after target payment");
        Number const principalAfter = targetAfter->at(sfPrincipalOutstanding);
        Number const scheduledAfter = scheduledInterest(targetAfter);
        Number const interestActual = vaultAfter->at(sfAssetsTotal) - assetsTotalBefore;
        Number const interestPaid = scheduledBefore - scheduledAfter;
        Number const credit = vaultAfter->at(sfAssetsAvailable) - assetsAvailableBefore;

        BEAST_EXPECT(interestActual < interestPaid);
        BEAST_EXPECT(isRounded(asset, interestActual, getVaultScale(vaultAfter)));
        // The vault credit floors the sum principalPaid + interestPaid at
        // AssetsAvailable's own posterior grid; interest is not floored into
        // AssetsTotal, which is only a derived cache.
        Number const principalPaid = principalBefore - principalAfter;
        Number const expectedCredit = Number(creditToPosteriorAvailableScale(
            vaultBefore,
            STAmount{asset, principalPaid + interestPaid},
            Number::RoundingMode::Downward));
        BEAST_EXPECT(credit == expectedCredit);
        BEAST_EXPECT(borrowerBefore - env.balance(borrower, asset).number() == credit);
        BEAST_EXPECT(scheduledAfter < scheduledBefore);
        BEAST_EXPECT(
            vaultAfter->at(sfYieldUnrealized) == yieldBefore + scheduledAfter - scheduledBefore);
        // Compare against the derived total; the stored AssetsTotal is a
        // floored cache once coarsened.
        BEAST_EXPECT(
            getAssetsTotal(vaultAfter) - Number(vaultAfter->at(sfAssetsAvailable)) ==
            principalAfter);
    }

    void
    testFixedPrecisionSpecialPayments()
    {
        using namespace jtx;
        using namespace loan;

        struct Row
        {
            char const* name = nullptr;
            bool late = false;
        };
        Row const rows[] = {
            {.name = "FixedPrecision base-scale overpayment", .late = false},
            {.name = "FixedPrecision base-scale late payment", .late = true},
        };
        for (auto const& row : rows)
        {
            testcase(row.name);

            Number const trustLimit{5'000'000};
            Number const lenderAmount{2'000'000};
            Number const borrowerAmount{500'000};
            FixedPrecisionIOU f{
                *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
            auto& [env, issuer, lender, borrower, asset] = f;

            auto brokerParams = fixedPrecisionBrokerParams();
            Number const debtMax{500'000};
            brokerParams.debtMax = debtMax;
            brokerParams.coverDeposit = 50'000;
            auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

            Number const loanPrincipal{100'000};
            std::uint32_t const lateInterestRatePercent = 24;
            Number const latePaymentFee{1};
            std::uint32_t const interestRatePercent = 12;
            std::uint32_t const overpaymentInterestRatePercent = 20;
            auto const loanKeylet = row.late
                ? originateLoan(
                      env,
                      broker,
                      borrower,
                      lender,
                      asset(loanPrincipal).value(),
                      {.paymentTotal = 12, .paymentInterval = 600},
                      kLateInterestRate(percentageToTenthBips(lateInterestRatePercent)),
                      kLatePaymentFee(asset(latePaymentFee).value()))
                : originateLoan(
                      env,
                      broker,
                      borrower,
                      lender,
                      asset(loanPrincipal).value(),
                      {
                          .paymentTotal = 3,
                          .paymentInterval = 24 * 60 * 60,
                          .flags = tfLoanOverpayment,
                      },
                      kInterestRate(percentageToTenthBips(interestRatePercent)),
                      kOverpaymentInterestRate(
                          percentageToTenthBips(overpaymentInterestRatePercent)));

            if (row.late)
            {
                auto const state = getCurrentState(env, broker, loanKeylet);
                using Duration = NetClock::duration;
                env.close(NetClock::time_point{Duration{state.nextPaymentDate + 1}});
                // Covers 3 periods plus a small margin.
                std::uint32_t const catchUpPeriods = 3;
                Number const catchUpMargin{100};
                Number const generousAmount =
                    roundPeriodicPayment(asset, state.periodicPayment, state.loanScale) *
                        catchUpPeriods +
                    asset(catchUpMargin).value();
                env(pay(borrower, loanKeylet.key, asset(generousAmount), tfLoanLatePayment));
                env.close();
            }
            else
            {
                Number const overpayAmount{50'000};
                env(pay(borrower, loanKeylet.key, asset(overpayAmount), tfLoanOverpayment));
                env.close();
            }

            auto const loanAfter = env.le(loanKeylet);
            auto const vaultAfter = env.le(broker.vaultKeylet());
            if (!BEAST_EXPECT(loanAfter && vaultAfter))
                return;
            checkFixedPrecisionVaultAssetsDeployed(
                *this, env, broker.vaultKeylet(), {}, {loanKeylet}, row.name);
            BEAST_EXPECT(getVaultVersion(vaultAfter) == VaultVersion::FixedPrecision);
            BEAST_EXPECT(vaultAfter->at(sfYieldUnrealized) == scheduledInterest(loanAfter));
            expectPrincipalIsVaultDebt(vaultAfter, loanAfter);
        }
    }

    void
    testFixedPrecisionIntegralPayments()
    {
        using namespace jtx;

        for (auto const assetType : {AssetType::XRP, AssetType::MPT})
        {
            testcase << "FixedPrecision regular LoanPay "
                     << (assetType == AssetType::XRP ? "XRP" : "MPT");

            Env env{*this, fixedPrecisionFeatures()};
            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            BrokerParameters brokerParams;
            brokerParams.vaultDeposit = 100'000;
            brokerParams.debtMax = 25'000;
            brokerParams.coverDeposit = 1'000;
            brokerParams.managementFeeRate = TenthBips16{0};
            LoanParameters const loanParams{
                .account = borrower,
                .counter = lender,
                .principalRequest = 1'000,
                .payTotal = 2,
                .payInterval = 24 * 60 * 60,
            };

            auto const loanOpt =
                createLoan(env, assetType, brokerParams, loanParams, issuer, lender, borrower);
            if (BEAST_EXPECT(loanOpt); !loanOpt)
                continue;
            auto const& [broker, loanKeylet, unusedBrokerPseudo] = *loanOpt;

            auto const state = getCurrentState(env, broker, loanKeylet);
            topUpBorrower(env, broker, issuer, borrower, state, std::nullopt);
            Number const payment =
                roundPeriodicPayment(broker.asset, state.periodicPayment, state.loanScale);
            env(loan::pay(borrower, loanKeylet.key, STAmount{broker.asset, payment}));
            env.close();

            auto const loanAfter = env.le(loanKeylet);
            auto const vaultAfter = env.le(broker.vaultKeylet());
            if (!BEAST_EXPECT(loanAfter && vaultAfter))
                continue;
            checkFixedPrecisionVaultAssetsDeployed(
                *this, env, broker.vaultKeylet(), {}, {loanKeylet}, "after integral payment");
            BEAST_EXPECT(getVaultVersion(vaultAfter) == VaultVersion::FixedPrecision);
            BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == state.paymentRemaining - 1);
            expectPrincipalIsVaultDebt(vaultAfter, loanAfter);
        }
    }

    void
    testFixedPrecisionYieldAcrossLoans()
    {
        testcase("FixedPrecision YieldUnrealized equals three-loan sum");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{10'000'000};
        Number const lenderAmount{3'000'000};
        Number const borrowerAmount{1'000'000};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        Number const vaultDeposit{2'000'000};
        Number const debtMax{1'000'000};
        brokerParams.vaultDeposit = vaultDeposit;
        brokerParams.debtMax = debtMax;
        brokerParams.coverDeposit = 100'000;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        std::size_t const loanCount = 3;
        Number const loanPrincipal{100'000};
        std::uint32_t const interestRatePercent = 12;
        std::vector<Keylet> loans;
        loans.reserve(loanCount);
        for (std::size_t i = 0; i < loanCount; ++i)
        {
            loans.push_back(originateLoan(
                env,
                broker,
                borrower,
                lender,
                asset(loanPrincipal).value(),
                {.paymentTotal = 2, .paymentInterval = 24 * 60 * 60},
                kInterestRate(percentageToTenthBips(interestRatePercent))));
        }

        auto const expectedYield = [&] {
            Number result;
            for (auto const& loanKeylet : loans)
            {
                auto const loan = env.le(loanKeylet);
                if (BEAST_EXPECT(loan))
                    result += scheduledInterest(loan);
            }
            return result;
        };

        auto vault = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vault))
            return;
        BEAST_EXPECT(vault->at(sfYieldUnrealized) == expectedYield());

        // Pay two of the three loans.
        std::size_t const paidLoanCount = 2;
        for (std::size_t i = 0; i < paidLoanCount; ++i)
        {
            auto const state = getCurrentState(env, broker, loans[i]);
            Number const payment =
                roundPeriodicPayment(asset, state.periodicPayment, state.loanScale);
            env(pay(borrower, loans[i].key, asset(payment)));
            env.close();
        }

        vault = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vault))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, loans, "after two of three loans paid");
        BEAST_EXPECT(vault->at(sfYieldUnrealized) == expectedYield());
    }

    void
    testFixedPrecisionYieldAfterOverpaymentAndLatePayment()
    {
        testcase(
            "FixedPrecision YieldUnrealized equals the open-loan sum after overpayment and "
            "late payment");

        using namespace jtx;
        using namespace loan;

        Number const trustLimit{10'000'000};
        Number const lenderAmount{3'000'000};
        Number const borrowerAmount{1'000'000};
        FixedPrecisionIOU f{
            *this, fixedPrecisionFeatures(), trustLimit, lenderAmount, borrowerAmount};
        auto& [env, issuer, lender, borrower, asset] = f;

        auto brokerParams = fixedPrecisionBrokerParams();
        Number const vaultDeposit{2'000'000};
        Number const debtMax{1'000'000};
        brokerParams.vaultDeposit = vaultDeposit;
        brokerParams.debtMax = debtMax;
        brokerParams.coverDeposit = 100'000;
        auto const broker = createVaultAndBroker(env, asset, lender, brokerParams);

        Number const loanPrincipal{100'000};
        std::uint32_t const interestRatePercent = 12;
        std::uint32_t const overpaymentInterestRatePercent = 20;
        std::uint32_t const lateInterestRatePercent = 24;
        Number const latePaymentFee{1};

        // One loan each for overpayment, late payment, and an untouched
        // loan still accruing scheduled interest.
        auto const overpaidLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(loanPrincipal).value(),
            {.paymentTotal = 3, .paymentInterval = 24 * 60 * 60, .flags = tfLoanOverpayment},
            kInterestRate(percentageToTenthBips(interestRatePercent)),
            kOverpaymentInterestRate(percentageToTenthBips(overpaymentInterestRatePercent)));
        auto const lateLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(loanPrincipal).value(),
            {.paymentTotal = 12, .paymentInterval = 600},
            kInterestRate(percentageToTenthBips(interestRatePercent)),
            kLateInterestRate(percentageToTenthBips(lateInterestRatePercent)),
            kLatePaymentFee(asset(latePaymentFee).value()));
        auto const untouchedLoan = originateLoan(
            env,
            broker,
            borrower,
            lender,
            asset(loanPrincipal).value(),
            {.paymentTotal = 3, .paymentInterval = 24 * 60 * 60},
            kInterestRate(percentageToTenthBips(interestRatePercent)));

        std::vector<Keylet> const loans{overpaidLoan, lateLoan, untouchedLoan};
        auto const expectedYield = [&] {
            Number result;
            for (auto const& loanKeylet : loans)
            {
                auto const loan = env.le(loanKeylet);
                if (BEAST_EXPECT(loan))
                    result += scheduledInterest(loan);
            }
            return result;
        };

        auto vault = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vault))
            return;
        BEAST_EXPECT(vault->at(sfYieldUnrealized) == expectedYield());

        // Overpay the first loan.
        Number const overpayAmount{50'000};
        env(pay(borrower, overpaidLoan.key, asset(overpayAmount), tfLoanOverpayment));
        env.close();

        // Pay the second loan late.
        auto const lateState = getCurrentState(env, broker, lateLoan);
        using Duration = NetClock::duration;
        env.close(NetClock::time_point{Duration{lateState.nextPaymentDate + 1}});
        // Covers 3 periods plus a small margin.
        std::uint32_t const catchUpPeriods = 3;
        Number const catchUpMargin{100};
        Number const generousAmount =
            roundPeriodicPayment(asset, lateState.periodicPayment, lateState.loanScale) *
                catchUpPeriods +
            asset(catchUpMargin).value();
        env(pay(borrower, lateLoan.key, asset(generousAmount), tfLoanLatePayment));
        env.close();

        // The third loan is left untouched, still contributing its own
        // scheduled interest to the sum.
        vault = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vault))
            return;
        checkFixedPrecisionVaultAssetsDeployed(
            *this, env, broker.vaultKeylet(), {}, loans, "after overpayment and late payment");
        BEAST_EXPECT(vault->at(sfYieldUnrealized) == expectedYield());
    }

    void
    runAmendmentIndependent()
    {
        testLoanSetNearZeroInterestRateSucceeds();
        testLoanPayAtExactDueDateSucceedsPostAmendment();
        testLoanPayAtExactDueDateFailsPreAmendment();
        testLoanLatePaymentAtExactDueDateRejectedPostAmendment();
        testLoanPayCatchUpFeeAtExactDueDatePostAmendment();
        testLoanPayCatchUpFeeAtExactDueDatePreAmendment();
        testRepayIntoUnauthorizedVault();
        testLoanPaySelfBrokerExistingLineDefaultRipple();
        testFixedPrecisionScheduledPayment();
        testFixedPrecisionRedirectedFeeRounding();
        testRedirectedFeeCoverRounding();
        testFixedPrecisionCoarsenedPayments();
        testFixedPrecisionCoarsenedSingleLoanTerminal();
        testFixedPrecisionCoarsenedInterestPayment();
        testFixedPrecisionSpecialPayments();
        testFixedPrecisionIntegralPayments();
        testFixedPrecisionYieldAcrossLoans();
        testFixedPrecisionYieldAfterOverpaymentAndLatePayment();
        testOverpaymentManagementFee(fixedPrecisionFeatures());
    }

    // Tests run under each entry in amendmentCombinations().
    void
    runAmendmentSensitive(FeatureBitset features)
    {
#if LOAN_TODO
        testLoanPayLateFullPaymentBypassesPenalties(features);
#endif
        testLoanPayFundsConservedPayeeBelowReserve(features);
        testOverpaymentManagementFee(features);
        testDosLoanPay(features);
        testLoanNextPaymentDueDateOverflow(features);
    }

public:
    void
    run() override
    {
        runAmendmentIndependent();
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            runAmendmentSensitive(features);
        // The start date of a loan before fixLendingProtocolV1_2.
        testLoanNextPaymentDueDateOverflow(all_ - fixLendingProtocolV1_2);
    }
};

BEAST_DEFINE_TESTSUITE(LoanPay, tx, xrpl);

}  // namespace xrpl::test
