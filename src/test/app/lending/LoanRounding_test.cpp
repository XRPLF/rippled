#include <test/app/lending/LoanTestBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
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
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::test {

class LoanRounding_test : public LoanTestBase
{
private:
    void
    testDustManipulation(FeatureBitset features)
    {
        testcase("Dust manipulation");

        using namespace jtx;
        using namespace std::chrono_literals;
        Env env{*this, features};

        // Setup: Create accounts
        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};
        Account const victim{"victim"};

        env.fund(XRP(1'000'000'00), issuer, lender, borrower, victim);
        env.close();

        // Step 1: Create vault with IOU asset
        auto const asset = issuer["USD"];
        env(trust(lender, asset(100000)));
        env(trust(borrower, asset(100000)));
        env(trust(victim, asset(100000)));
        env(pay(issuer, lender, asset(50000)));
        env(pay(issuer, borrower, asset(50000)));
        env(pay(issuer, victim, asset(50000)));
        env.close();

        BrokerParameters const brokerParams{
            .vaultDeposit = 10000,
            .debtMax = Number{0},
            .coverRateMin = TenthBips32{1000},
            .coverRateLiquidation = TenthBips32{2500},
        };

        auto broker = createVaultAndBroker(env, asset, lender, brokerParams);

        auto const loanKeyletOpt = [&] -> std::optional<Keylet> {
            auto const brokerSle = env.le(keylet::loanBroker(broker.brokerID));
            if (!BEAST_EXPECT(brokerSle))
                return std::nullopt;

            // Broker has no loans
            BEAST_EXPECT(brokerSle->at(sfOwnerCount) == 0);

            // The loan keylet is based on the LoanSequence of the
            // _LOAN_BROKER_ object.
            auto const loanSequence = brokerSle->at(sfLoanSequence);
            return keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));
        }();
        if (!loanKeyletOpt)
            return;

        auto const& vaultKeylet = broker.vaultKeylet();

        {
            auto const vaultSle = env.le(vaultKeylet);
            Number const assetsTotal = vaultSle->at(sfAssetsTotal);
            Number const assetsAvail = vaultSle->at(sfAssetsAvailable);

            log << "Before loan creation:" << std::endl;
            log << "  AssetsTotal: " << assetsTotal << std::endl;
            log << "  AssetsAvailable: " << assetsAvail << std::endl;
            log << "  Difference: " << (assetsTotal - assetsAvail) << std::endl;

            // before the loan the assets total and available should be equal
            BEAST_EXPECT(assetsAvail == assetsTotal);
            BEAST_EXPECT(assetsAvail == broker.asset(brokerParams.vaultDeposit).number());
        }

        Keylet const& loanKeylet = *loanKeyletOpt;

        LoanParameters const loanParams{
            .account = lender,
            .counter = borrower,
            .principalRequest = Number{100},
            .interest = TenthBips32{1922},
            .payTotal = 5816,
            .payInterval = 86400 * 6,
            .gracePd = 86400 * 5,
        };

        env(loanParams(env, broker));
        env.close();

        // Wait for loan to be late enough to default
        env.close(std::chrono::seconds(86400 * 40));  // 40 days

        {
            auto const vaultSle = env.le(vaultKeylet);
            Number const assetsTotal = vaultSle->at(sfAssetsTotal);
            Number const assetsAvail = vaultSle->at(sfAssetsAvailable);

            log << "After loan creation:" << std::endl;
            log << "  AssetsTotal: " << assetsTotal << std::endl;
            log << "  AssetsAvailable: " << assetsAvail << std::endl;
            log << "  Difference: " << (assetsTotal - assetsAvail) << std::endl;

            auto const loanSle = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanSle))
                return;
            auto const state = constructLoanState(loanSle);

            log << "Loan state:" << std::endl;
            log << "  ValueOutstanding: " << state.valueOutstanding << std::endl;
            log << "  PrincipalOutstanding: " << state.principalOutstanding << std::endl;
            log << "  InterestOutstanding: " << state.interestOutstanding() << std::endl;
            log << "  InterestDue: " << state.interestDue << std::endl;
            log << "  FeeDue: " << state.managementFeeDue << std::endl;

            // after loan creation the assets total and available should
            // reflect the value of the loan
            BEAST_EXPECT(assetsAvail < assetsTotal);
            BEAST_EXPECT(
                assetsAvail ==
                broker.asset(brokerParams.vaultDeposit - loanParams.principalRequest).number());
            BEAST_EXPECT(
                assetsTotal ==
                broker.asset(brokerParams.vaultDeposit + state.interestDue).number());
        }

        // Step 7: Trigger default (dust adjustment will occur)
        env(jtx::loan::manage(lender, loanKeylet.key, tfLoanDefault));
        env.close();

        // Step 8: Verify phantom assets created
        {
            auto const vaultSle2 = env.le(vaultKeylet);
            Number const assetsTotal2 = vaultSle2->at(sfAssetsTotal);
            Number const assetsAvail2 = vaultSle2->at(sfAssetsAvailable);

            log << "After default:" << std::endl;
            log << "  AssetsTotal: " << assetsTotal2 << std::endl;
            log << "  AssetsAvailable: " << assetsAvail2 << std::endl;
            log << "  Difference: " << (assetsTotal2 - assetsAvail2) << std::endl;

            // after a default the assets total and available should be equal
            BEAST_EXPECT(assetsAvail2 == assetsTotal2);
        }
    }

    void
    testRoundingAllowsUndercoverage(FeatureBitset features)
    {
        testcase("Minimum cover rounding allows undercoverage (XRP)");

        using namespace jtx;
        using namespace loan_broker;

        Env env{*this, features};

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(200'000), lender, borrower);
        env.close();

        // Vault with XRP asset
        Vault const vault{env};
        auto [vaultCreate, vaultKeylet] = vault.create({.owner = lender, .asset = xrpIssue()});
        env(vaultCreate);
        env.close();
        BEAST_EXPECT(env.le(vaultKeylet));

        // Seed the vault with XRP so it can fund the loan principal
        PrettyAsset const xrpAsset{xrpIssue(), 1};

        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000,
            .debtMax = Number{0},
            .coverRateMin = TenthBips32{10'000},
            .coverDeposit = 82,
        };

        auto const brokerInfo = createVaultAndBroker(env, xrpAsset, lender, brokerParams);
        // Create a loan with principal 804 XRP and 0% interest (so
        // DebtTotal increases by exactly 804)
        env(loan::set(borrower, brokerInfo.brokerID, xrpAsset(804).value()),
            loan::kInterestRate(TenthBips32(0)),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2));
        BEAST_EXPECT(env.ter() == tesSUCCESS);
        env.close();

        // Verify DebtTotal is exactly 804
        if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            log << *brokerSle << std::endl;
            BEAST_EXPECT(brokerSle->at(sfDebtTotal) == Number(804));
        }

        // Attempt to withdraw 2 XRP to self, leaving 80 XRP CoverAvailable.
        // The minimum is 80.4 XRP, which rounds up to 81 XRP, so this fails.
        env(coverWithdraw(lender, brokerInfo.brokerID, xrpAsset(2).value()),
            Ter(tecINSUFFICIENT_FUNDS));
        BEAST_EXPECT(env.ter() == tecINSUFFICIENT_FUNDS);
        env.close();

        // Attempt to withdraw 1 XRP to self, leaving 81 XRP CoverAvailable.
        // because that leaves sufficient cover, this succeeds
        env(coverWithdraw(lender, brokerInfo.brokerID, xrpAsset(1).value()));
        BEAST_EXPECT(env.ter() == tesSUCCESS);
        env.close();

        // Validate CoverAvailable == 81 XRP and DebtTotal remains 804
        if (auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            BEAST_EXPECT(brokerSle))
        {
            log << *brokerSle << std::endl;
            BEAST_EXPECT(brokerSle->at(sfCoverAvailable) == xrpAsset(81).value());
            BEAST_EXPECT(brokerSle->at(sfDebtTotal) == Number(804));

            // Also demonstrate that the true minimum (804 * 10%) exceeds 80
            auto const theoreticalMin = tenthBipsOfValue(Number(804), TenthBips32(10'000));
            log << "Theoretical min cover: " << theoreticalMin << std::endl;
            BEAST_EXPECT(Number(804, -1) == theoreticalMin);
        }
    }

    void
    testYieldTheftRounding(std::uint32_t flags)
    {
        testcase("Rounding manipulation does not permit yield theft");
        using namespace jtx;
        using namespace loan;

        // 1. Setup Environment
        Env env(*this, all_);
        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(1000), issuer, lender, borrower);
        env.close();

        // 2. Asset Selection
        PrettyAsset const iou = issuer["USD"];
        env(trust(lender, iou(100'000'000)));
        env(trust(borrower, iou(100'000'000)));
        env(pay(issuer, lender, iou(100'000'000)));
        env(pay(issuer, borrower, iou(100'000'000)));
        env.close();

        // 3. Create Vault and Broker with High Debt Limit (100M)
        auto const brokerInfo = createVaultAndBroker(
            env,
            iou,
            lender,
            {
                .vaultDeposit = 5'000'000,
                .debtMax = Number{100'000'000},
                .coverDeposit = 500'000,
            });
        auto const [currentSeq, vaultKeylet] = [&] {
            auto const brokerSle = env.le(keylet::loanBroker(brokerInfo.brokerID));
            if (!BEAST_EXPECT(brokerSle))
                return std::make_tuple(0u, keylet::unchecked(beast::kZero));
            auto const currentSeq = brokerSle->at(sfLoanSequence);
            auto const vaultKeylet = keylet::vault(brokerSle->at(sfVaultID));
            return std::make_tuple(currentSeq, vaultKeylet);
        }();

        // 4. Loan Parameters (Attack Vector)
        Number const principal = 1'000'000;
        TenthBips32 const interestRate = TenthBips32{1};  // 0.001%
        std::uint32_t const paymentInterval = 86400;
        std::uint32_t const paymentTotal = 3650;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        env(set(borrower, brokerInfo.brokerID, iou(principal).value(), flags),
            Sig(sfCounterpartySignature, lender),
            loan::kInterestRate(interestRate),
            loan::kPaymentInterval(paymentInterval),
            loan::kPaymentTotal(paymentTotal),
            Fee(loanSetFee));
        env.close();

        // --- RETRIEVE OBJECTS & SETUP ATTACK ---

        auto const borrowerBalance = [&] { return env.balance(borrower, iou); };
        auto const borrowerScale = static_cast<STAmount const&>(borrowerBalance()).exponent();

        auto const loanKeylet =
            keylet::loan(brokerInfo.brokerID, SeqProxy::rawSequence(currentSeq));
        auto const maybePeriodicPayment = [&] -> std::optional<STAmount> {
            auto const loanSle = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanSle))
                return std::nullopt;
            // Construct Payment
            return STAmount{iou, loanSle->at(sfPeriodicPayment)};
        }();
        if (!maybePeriodicPayment)
            return;
        auto const periodicPayment = *maybePeriodicPayment;
        auto const roundedPayment =
            roundToScale(periodicPayment, borrowerScale, Number::RoundingMode::Upward);

        // ATTACK: Add dust buffer (1e-9) to force 'excess' logic execution
        STAmount const paymentBuffer{iou, Number(1, -9)};
        STAmount const attackPayment = periodicPayment + paymentBuffer;

        auto const maybeInitialVaultAssets = [&] -> std::optional<Number> {
            auto const vault = env.le(vaultKeylet);
            if (!BEAST_EXPECT(vault))
                return std::nullopt;
            return vault->at(sfAssetsTotal);
        }();
        if (!maybeInitialVaultAssets)
            return;
        auto const initialVaultAssets = *maybeInitialVaultAssets;

        // 5. Execution Loop
        // fixLendingProtocolV1_2 re-aligns the value after an overpayment and computes
        // the amortization factor exactly, so the first overpayment is applied.
        int const firstAppliedOverpayment =
            env.current()->rules().enabled(fixLendingProtocolV1_2) ? 0 : 2;
        int yieldTheftCount = 0;
        auto previousAssetsTotal = initialVaultAssets;

        for (int i = 0; i < 100; ++i)
        {
            auto const balanceBefore = borrowerBalance();
            env(pay(borrower, loanKeylet.key, attackPayment, flags));
            env.close();
            auto const borrowerDelta = balanceBefore - borrowerBalance();
            BEAST_EXPECT(borrowerDelta.signum() == roundedPayment.signum());

            auto const loanSle = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanSle))
                break;
            auto const updatedPayment = STAmount{iou, loanSle->at(sfPeriodicPayment)};
            BEAST_EXPECT(
                (roundToScale(updatedPayment, borrowerScale, Number::RoundingMode::Upward) ==
                 roundedPayment));
            BEAST_EXPECT(
                (updatedPayment == periodicPayment) ||
                (flags == tfLoanOverpayment && i >= firstAppliedOverpayment &&
                 updatedPayment < periodicPayment));

            auto const currentVaultSle = env.le(vaultKeylet);
            if (!BEAST_EXPECT(currentVaultSle))
                break;

            auto const currentAssetsTotal = currentVaultSle->at(sfAssetsTotal);
            auto const delta = currentAssetsTotal - previousAssetsTotal;

            BEAST_EXPECT(
                (delta == beast::kZero && borrowerDelta <= roundedPayment) ||
                (delta > beast::kZero && borrowerDelta > roundedPayment));

            // If tx succeeded but Assets Total didn't change, interest was
            // stolen.
            if (delta == beast::kZero && borrowerDelta > roundedPayment)
            {
                yieldTheftCount++;
            }

            previousAssetsTotal = currentAssetsTotal;
        }

        BEAST_EXPECTS(yieldTheftCount == 0, std::to_string(yieldTheftCount));
    }

    // Regression for the dual-rounding fix at coarse (integer-MPT) scale.
    //
    // Loan: P=1, r=50% (50000 tenth-bips), n=3, yearly interval. The
    // amortization schedule produces a fractional principal
    // (~0.47) which under round-to-nearest collapses to 0 in a single
    // step, causing `doPayment`'s strict `>` assertion on principal to
    // fire mid-loan. With fixCleanup3_2_0 enabled, principal is rounded
    // upward (sticks at 1 across the first two periods) and only clears
    // in the final payment.
    //
    // The test pays one period at a time across three LoanPay
    // transactions and verifies the loan completes (paymentRemaining=0)
    // with totals matching the loan's economics (1 principal + 2 interest).
    // Also run under featureLendingProtocolV1_1: ValidLoan must allow the
    // two sticking pays (TVO falls, PO does not) and the final clear
    // (PaymentRemaining 0, NextPaymentDueDate 0).
    void
    testIntegerScalePrincipalSticks(FeatureBitset features)
    {
        // Without fixCleanup3_2_0, this behavior will abort the server, so
        // don't run without it.
        if (!features[fixCleanup3_2_0])
            return;

        testcase("edge: integer MPT principal stuck mid-loan completes via final");

        using namespace jtx;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(100'000), issuer, lender, borrower);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.maxAmt = 100'000, .flags = tfMPTCanTransfer});
        PrettyAsset const asset{mptt.issuanceID()};

        mptt.authorize({.account = lender});
        mptt.authorize({.account = borrower});

        env(pay(issuer, lender, asset(10'000)));
        env(pay(issuer, borrower, asset(10'000)));
        env.close();

        // createVaultAndBroker promotes the vault to ClosedEnded under
        // featureLendingProtocolV1_1 (LoanBrokerSet rejects open-ended).
        BrokerParameters const params{
            .vaultDeposit = Number{5'000},
            .debtMax = Number{100},
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };
        BrokerInfo const broker = createVaultAndBroker(env, asset, lender, params);

        auto const loanKeylet = nextLoanKeylet(env, broker);
        env(loan::set(borrower, broker.brokerID, Number{1}),
            Sig(sfCounterpartySignature, lender),
            loan::kInterestRate(TenthBips32{50'000}),
            loan::kPaymentTotal(3),
            loan::kPaymentInterval(31'536'000),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const borrowerStart = env.balance(borrower, asset).value();

        // Three separate periodic payments of 1 each. Expected per-period
        // evolution at integer MPT scale (TVO = PO + interestDue +
        // managementFeeDue):
        //   start:        PO=1, TVO=3, paymentRemaining=3
        //   after pay #1: PO=1, TVO=2, paymentRemaining=2  (principal sticks)
        //   after pay #2: PO=1, TVO=1, paymentRemaining=1  (principal sticks)
        //   after pay #3: PO=0, TVO=0, paymentRemaining=0  (final clears)
        std::array<Number, 3> const expectedPO{Number{1}, Number{1}, Number{0}};
        std::array<Number, 3> const expectedTVO{Number{2}, Number{1}, Number{0}};
        std::array<std::uint32_t, 3> const expectedRemaining{2, 1, 0};

        for (int i = 0; i < 3; ++i)
        {
            env(loan::pay(borrower, loanKeylet.key, asset(1)), Ter(tesSUCCESS));
            env.close();

            auto const sle = env.le(loanKeylet);
            if (!BEAST_EXPECT(sle))
                return;
            BEAST_EXPECT(sle->at(sfPrincipalOutstanding) == expectedPO[i]);
            BEAST_EXPECT(sle->at(sfTotalValueOutstanding) == expectedTVO[i]);
            BEAST_EXPECT(sle->at(sfPaymentRemaining) == expectedRemaining[i]);
            if (expectedRemaining[i] == 0)
                BEAST_EXPECT(sle->at(~sfNextPaymentDueDate).value_or(0) == 0);
        }

        // Borrower paid 3 total regardless of fee split (1 principal + 2
        // interest+fee, matching loan economics).
        auto const borrowerEnd = env.balance(borrower, asset).value();
        BEAST_EXPECT(borrowerStart - borrowerEnd == asset(3).value());
    }

#if LOAN_TODO
    void
    testLoanCoverMinimumRoundingExploit(FeatureBitset features)
    {
        auto testLoanCoverMinimumRoundingExploit = [&, this](Number const& principalRequest) {
            testcase << "LoanBrokerCoverClawback drains cover via rounding"
                     << " principalRequested=" << to_string(principalRequest);

            using namespace jtx;
            using namespace loan;
            using namespace loan_broker;

            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            env.fund(XRP(1'000'000'000), issuer, lender, borrower);
            env.close();

            env(fset(issuer, asfAllowTrustLineClawback));
            env.close();

            PrettyAsset const asset = issuer[iouCurrency];
            env(trust(lender, asset(2'000'0000)));
            env(trust(borrower, asset(2'000'0000)));
            env.close();

            env(pay(issuer, lender, asset(2'000'0000)));
            env.close();

            BrokerParameters brokerParams{.debtMax = 0, .coverRateMin = TenthBips32{10'000}};
            BrokerInfo broker{createVaultAndBroker(env, asset, lender, brokerParams)};

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            auto createTx = env.jt(
                set(borrower, broker.brokerID, principalRequest),
                Sig(sfCounterpartySignature, lender),
                loanSetFee,
                kPaymentInterval(600),
                kPaymentTotal(1),
                kGracePeriod(60));
            env(createTx);
            env.close();

            auto const brokerBefore = env.le(keylet::loanBroker(broker.brokerID));
            BEAST_EXPECT(brokerBefore);
            if (!brokerBefore)
                return;

            Number const debtOutstanding = brokerBefore->at(sfDebtTotal);
            Number const coverAvailableBefore = brokerBefore->at(sfCoverAvailable);

            BEAST_EXPECT(debtOutstanding > Number{});
            BEAST_EXPECT(coverAvailableBefore > Number{});

            log << "debt=" << to_string(debtOutstanding)
                << " cover_available=" << to_string(coverAvailableBefore);

            env(coverClawback(issuer, 0), loanBrokerID(broker.brokerID));
            env.close();

            auto const brokerAfter = env.le(keylet::loanBroker(broker.brokerID));
            BEAST_EXPECT(brokerAfter);
            if (!brokerAfter)
                return;

            Number const debtAfter = brokerAfter->at(sfDebtTotal);
            // the debt has not changed
            BEAST_EXPECT(debtAfter == debtOutstanding);

            Number const coverAvailableAfter = brokerAfter->at(sfCoverAvailable);

            // since the cover rate min != 0, the cover available should not
            // be zero
            BEAST_EXPECT(coverAvailableAfter != Number{});
        };

        // Call the lambda with different principal values
        testLoanCoverMinimumRoundingExploit(Number{1, -30});  // 1e-30 units
        testLoanCoverMinimumRoundingExploit(Number{1, -20});  // 1e-20 units
        testLoanCoverMinimumRoundingExploit(Number{1, -10});  // 1e-10 units
        testLoanCoverMinimumRoundingExploit(Number{1, 1});    // 1e-10 units
    }
#endif

    // A residual overpayment can reduce the stored principal by one scale-unit
    // *less* than computeOverpaymentComponents predicts, firing the
    // "principal change agrees" XRPL_ASSERT_PARTS in doOverpayment:
    //
    //   trackedPrincipalDelta == principalOutstanding - newPrincipalOutstanding
    //
    // tryOverpayment re-amortizes the loan at the reduced principal, then
    // re-derives the theoretical principal from the new periodic payment via
    // (P * paymentFactor) / paymentFactor. That round-trip is not exact in
    // Number's 19-digit arithmetic; a positive residual pushes the recomputed
    // principal a hair above the exact grid point `oldPrincipal - delta`, and
    // the Upward rounding in tryOverpayment then bumps it a full scale-unit
    // higher. The principal therefore drops by `delta - 1 unit`, not `delta`.
    //
    // Concrete case (isolated, at the tryOverpayment level):
    // A 100 USD loan at the minimum non-zero rate, 3 payments, loanScale -10.
    // After one regular payment (principalOutstanding 66.6666666674) a residual overpayment of
    // 0.049999998 yields trackedPrincipalDelta 0.048999998 but only reduces the principal by
    // 0.0489999979 (newPrincipal 66.6176666695) — short by 1e-10.
    //
    // With fixCleanup3_2_0, tryOverpayment pins the new principal to the exact,
    // on-grid reduction (oldPrincipal - trackedPrincipalDelta) instead of the
    // lossy (P*factor)/factor round-trip, so the assertion holds and the
    // overpayment applies cleanly. The three "principal change agrees" /
    // "interest paid agrees" / "principal payment matches" assertions are
    // gated behind the same amendment, so without it they are disabled (the
    // server does not abort) and the loan keeps the pre-amendment computation.
    //
    // The test runs the same scenario under both amendment settings and checks
    // the stored principal against a ground-truth value derived independently of
    // the loan-state computation under test.
    void
    testBugOverpaymentPrincipalChange()
    {
        testcase("bug: doOverpayment asserts 'principal change agrees'");

        using namespace jtx;
        using namespace loan;
        using namespace xrpl::detail;

        struct Params
        {
            TenthBips32 interestRate;
            TenthBips16 managementFeeRate;
            std::uint32_t paymentTotal;
            std::uint32_t paymentInterval;
            std::int64_t principal;
            Number overpayment;
            TenthBips32 overpaymentInterestRate;
            TenthBips32 overpaymentFeeRate;
            std::optional<int> vaultScale;
        };

        struct Result
        {
            Number principalOutstanding;  // stored principal after the LoanPay
            Number expectedNewPrincipal;  // ground truth, independent of the fix
            Number managementFeeChange;   // managementFeeOutstanding after - before
            Number unit;                  // one scale-unit at the loan scale
        };

        auto const runScenario = [this](FeatureBitset features, Params const& p) -> Result {
            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"vaultOwner"};
            Account const borrower{"borrower"};

            PrettyAsset const iouAsset = createFundedRippleIouAsset(env, issuer, lender, borrower);
            Asset const asset = iouAsset.raw();

            auto const broker = createVaultAndBroker(
                env,
                iouAsset,
                lender,
                {
                    .vaultDeposit = 900'000,
                    .debtMax = 0,
                    .managementFeeRate = p.managementFeeRate,
                    .vaultScale = p.vaultScale,
                });

            auto const brokerSle = env.le(broker.brokerKeylet());
            BEAST_EXPECT(brokerSle);
            auto const loanSequence = brokerSle ? brokerSle->at(sfLoanSequence) : 0;
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

            env(set(borrower, broker.brokerID, Number{p.principal}, tfLoanOverpayment),
                Sig(sfCounterpartySignature, lender),
                kInterestRate(p.interestRate),
                kPaymentTotal(p.paymentTotal),
                kPaymentInterval(p.paymentInterval),
                kGracePeriod(p.paymentInterval),
                kOverpaymentFee(p.overpaymentFeeRate),
                kOverpaymentInterestRate(p.overpaymentInterestRate),
                Fee(env.current()->fees().base * 2),
                Ter(tesSUCCESS));
            env.close();

            // The single LoanPay below makes one regular payment (the overpayment
            // is smaller than one period) and leaves the residual as an
            // overpayment.
            auto const s = getCurrentState(env, broker, loanKeylet);
            auto const periodicRate = loanPeriodicRate(s.interestRate, s.paymentInterval);
            auto const onePeriod = computePaymentComponents(
                env.current()->rules(),
                asset,
                s.loanScale,
                s.totalValue,
                s.principalOutstanding,
                s.managementFeeOutstanding,
                s.periodicPayment,
                periodicRate,
                s.paymentRemaining,
                p.managementFeeRate);

            // Ground truth: the stored principal must drop by exactly the regular
            // payment's principal portion plus the overpayment's principal
            // portion. computeOverpaymentComponents depends only on the
            // overpayment amount and rates (not on the loan-state computation
            // under test), so it is an independent oracle. Both components are
            // computed under the same rules as the env so the payment factor
            // matches.
            auto const overpaymentComponents = computeOverpaymentComponents(
                env.current()->rules(),
                asset,
                s.loanScale,
                p.overpayment,
                p.overpaymentInterestRate,
                p.overpaymentFeeRate,
                p.managementFeeRate);
            Number const expectedNewPrincipal = s.principalOutstanding -
                onePeriod.trackedPrincipalDelta - overpaymentComponents.trackedPrincipalDelta;

            Number const managementFeeBefore = s.managementFeeOutstanding;

            STAmount const payAmount{asset, onePeriod.trackedValueDelta + p.overpayment};
            env(pay(borrower, loanKeylet.key, payAmount),
                Txflags(tfLoanOverpayment),
                Ter(tesSUCCESS));
            env.close();

            auto const loanSle = env.le(loanKeylet);
            BEAST_EXPECT(loanSle);

            return Result{
                .principalOutstanding = loanSle ? Number{loanSle->at(sfPrincipalOutstanding)} : 0,
                .expectedNewPrincipal = expectedNewPrincipal,
                .managementFeeChange =
                    (loanSle ? Number{loanSle->at(sfManagementFeeOutstanding)} : Number{0}) -
                    managementFeeBefore,
                .unit = Number{1, s.loanScale},
            };
        };

        // Scenario 1: the original near-zero-rate principal reproduction
        // (loanScale -10, no management fee). 0.049999998 is smaller than one
        // period, so it stays a residual overpayment.
        Params const principalCase{
            .interestRate = TenthBips32{1},
            .managementFeeRate = TenthBips16{0},
            .paymentTotal = 3,
            .paymentInterval = 60,
            .principal = 100,
            .overpayment = Number{49999998, -9},
            .overpaymentInterestRate = TenthBips32{1000},
            .overpaymentFeeRate = TenthBips32{1000},
            .vaultScale = 1,
        };

        // With fixCleanup3_2_0 the stored principal lands exactly on the
        // ground-truth grid point: it is reduced by exactly the overpayment's
        // principal portion. This is the key correctness check: if the principal
        // pin were removed (even with the assertions still gated off), the lossy
        // (P * factor) / factor round-trip would leave the principal one
        // scale-unit high and this would fail.
        Result const fixed = runScenario(all_, principalCase);
        BEAST_EXPECTS(
            fixed.principalOutstanding == fixed.expectedNewPrincipal,
            "fixed principal " + to_string(fixed.principalOutstanding) + " != expected " +
                to_string(fixed.expectedNewPrincipal));

        // Without the amendment the loan amortizes with the catastrophically
        // cancelling near-zero payment factor, so its schedule (and ground truth)
        // differ from the fixed case; the gated assertions keep the server from
        // aborting and the overpayment still lands exactly on that schedule.
        Result const legacy = runScenario(all_ - fixCleanup3_2_0, principalCase);
        BEAST_EXPECTS(
            legacy.principalOutstanding == legacy.expectedNewPrincipal,
            "legacy principal " + to_string(legacy.principalOutstanding) + " != expected " +
                to_string(legacy.expectedNewPrincipal));

        // Scenario 2: a normal-rate loan with a 10% management fee. At a normal
        // rate the payment factor is identical across the amendment, so toggling
        // fixCleanup3_2_0 isolates the fix. This overpayment (found by search)
        // lands on a state where both the principal and the management fee differ
        // by one scale-unit between the fixed and legacy paths.
        Params const feeCase{
            .interestRate = TenthBips32{10000},
            .managementFeeRate = TenthBips16{10000},
            .paymentTotal = 6,
            .paymentInterval = 30u * 24 * 60 * 60,
            .principal = 1000,
            .overpayment = Number{214367363, -10},
            .overpaymentInterestRate = TenthBips32{0},
            .overpaymentFeeRate = TenthBips32{0},
            .vaultScale = std::nullopt,
        };

        // fixLendingProtocolV1_2 sets the new value to the scheduled value, which
        // moves the legacy management fee by one unit; leave it out to isolate
        // fixCleanup3_2_0.
        Result const feeFixed = runScenario(all_ - fixLendingProtocolV1_2, feeCase);
        Result const feeLegacy =
            runScenario(all_ - fixCleanup3_2_0 - fixLendingProtocolV1_2, feeCase);

        // With the fix the principal is the exact reduction; without it the lossy
        // (P * factor) / factor round-trip leaves it one scale-unit high.
        BEAST_EXPECTS(
            feeFixed.principalOutstanding == feeFixed.expectedNewPrincipal,
            "fee-case fixed principal " + to_string(feeFixed.principalOutstanding) +
                " != expected " + to_string(feeFixed.expectedNewPrincipal));
        BEAST_EXPECTS(
            feeLegacy.principalOutstanding == feeLegacy.expectedNewPrincipal + feeLegacy.unit,
            "fee-case legacy principal " + to_string(feeLegacy.principalOutstanding) +
                " != expected " + to_string(feeLegacy.expectedNewPrincipal + feeLegacy.unit));

        // Management fee: the overpayment re-amortizes a fee-bearing loan, so the management fee
        // outstanding drops.
        //
        // Unlike the principal that is already at the correct precision, the re-amortized
        // management fee  is tenthBipsOfValue of the new schedule's gross interest, which depends
        // on the recomputed periodic payment. So the expected change below is a pinned constant
        // captured from a passing run a magic value only because there is nothing simpler to
        // compare against.
        //
        // At the integration level, toggling the amendment also changes the regular payment's
        // rounding so a fixed-vs-legacy comparison cannot isolate the overpayment management-fee
        // fix.
        BEAST_EXPECT(feeFixed.managementFeeChange == feeLegacy.managementFeeChange);
        BEAST_EXPECTS(
            (feeFixed.managementFeeChange == Number{-8219709543, -10}),
            "fee-case mgmt fee change " + to_string(feeFixed.managementFeeChange));
    }

    // An overpayment whose residual amount has more precision than loanScale
    // fires the isRounded(asset, overpayment, loanScale) assertion in
    // computeOverpaymentComponents (and a downstream "interest paid agrees"
    // assertion in doOverpayment). fixCleanup3_2_0 rounds the residual down
    // to loanScale before passing it in. The pre-amendment path can't be
    // tested here because the assertion fires in Debug builds and aborts
    // the test process — see the PR description for context.
    void
    testBugOverpayUnroundedAmount()
    {
        testcase("bug: computeOverpaymentComponents isRounded assertion");

        using namespace jtx;
        using namespace loan;
        Env env(*this, all_);

        Account const issuer{"issuer"};
        Account const lender{"vaultOwner"};
        Account const borrower{"borrower"};

        PrettyAsset const iouAsset = createFundedRippleIouAsset(env, issuer, lender, borrower);

        auto const broker = createVaultAndBroker(
            env,
            iouAsset,
            lender,
            {
                .vaultDeposit = 100'000,
                .debtMax = 5000,
                .managementFeeRate = TenthBips16{1000},
                .vaultScale = 1,
            });

        auto const sleBroker = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(sleBroker))
            return;
        auto const loanSequence = sleBroker->at(sfLoanSequence);
        auto const loanKeylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

        using namespace loan;
        env(set(borrower, broker.brokerID, Number{1000}, tfLoanOverpayment),
            Sig(sfCounterpartySignature, lender),
            kInterestRate(TenthBips32{10000}),
            kPaymentTotal(12),
            kPaymentInterval(60),
            kGracePeriod(60),
            kOverpaymentFee(TenthBips32{1000}),
            kOverpaymentInterestRate(TenthBips32{1000}),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        // periodic * 1.5 at 15-sig-digit precision: 125.000154585042. This
        // has too many digits to round cleanly to loanScale=-10, so the
        // overpayment residual fails the isRounded check.
        STAmount const payAmount{iouAsset.raw(), Number{125'000'154'585'042LL, -12}};
        env(pay(borrower, loanKeylet.key, payAmount), Txflags(tfLoanOverpayment), Ter(tesSUCCESS));
        env.close();
    }

    // An overpayment re-amortizes the loan from a theoretical state that is not on the loan scale
    // grid. tryOverpayment read its interest through LoanState::interestOutstanding, whose
    // assertion that the parts add up does not hold off the grid, so Debug builds aborted.
    // Without fixCleanup3_2_0 a 4% overpayment hit it; with it, a 60% one did.
    void
    testBugOverpayTheoreticalInterest(FeatureBitset features, int overpaymentPercent)
    {
        testcase << "bug: tryOverpayment asserts 'other values add up correctly', "
                 << overpaymentPercent << "% overpayment, fixCleanup3_2_0 "
                 << (features[fixCleanup3_2_0] ? "on" : "off") << ", fixLendingProtocolV1_2 "
                 << (features[fixLendingProtocolV1_2] ? "on" : "off");

        using namespace jtx;
        using namespace loan;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"vaultOwner"};
        Account const borrower{"borrower"};

        PrettyAsset const iouAsset = createFundedRippleIouAsset(env, issuer, lender, borrower);

        auto const broker = createVaultAndBroker(
            env,
            iouAsset,
            lender,
            {
                .vaultDeposit = 2002,
                .debtMax = 0,
                .coverRateMin = TenthBips32{0},
                .coverDeposit = 0,
                .managementFeeRate = TenthBips16{10'000},
                .coverRateLiquidation = TenthBips32{0},
                .vaultScale = 6,
            });

        auto const sleBroker = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(sleBroker))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(sleBroker->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, Number{1001}, tfLoanOverpayment),
            Sig(sfCounterpartySignature, lender),
            kLoanServiceFee(Number{1}),
            kInterestRate(TenthBips32{45'500}),
            kPaymentTotal(36),
            kPaymentInterval(31'536'000),
            kGracePeriod(60),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        auto const instalment = [&](Number const& extra) {
            auto const loan = env.le(loanKeylet);
            if (!BEAST_EXPECT(loan))
                return STAmount{};
            Number const periodic = roundPeriodicPayment(
                iouAsset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale));
            return STAmount{iouAsset.raw(), periodic + loan->at(sfLoanServiceFee) + extra};
        };

        for (int i = 0; i < 2; ++i)
        {
            env(pay(borrower, loanKeylet.key, instalment(Number{})), Ter(tesSUCCESS));
            env.close();
        }

        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        Number const principalBefore = loan->at(sfPrincipalOutstanding);
        Number const periodicBefore = loan->at(sfPeriodicPayment);
        Number const overpayment = roundToAsset(
            iouAsset.raw(),
            principalBefore * overpaymentPercent / 100,
            loan->at(sfLoanScale),
            Number::RoundingMode::Downward);

        env(pay(borrower, loanKeylet.key, instalment(overpayment)),
            Txflags(tfLoanOverpayment),
            Ter(tesSUCCESS));
        env.close();

        auto const after = env.le(loanKeylet);
        if (!BEAST_EXPECT(after))
            return;
        BEAST_EXPECT(after->at(sfPrincipalOutstanding) < principalBefore);
        // sfPeriodicPayment is only rewritten when the overpayment is applied,
        // so this fails if a guard rejected it.
        BEAST_EXPECT(after->at(sfPeriodicPayment) < periodicBefore);
    }

    // Pre-fixCleanup3_4_0 bug: VaultWithdraw for a fixed *share* amount that
    // rounds to zero assets trips tecINVARIANT_FAILED instead of failing
    // cleanly or succeeding, depending on why it's zero. The fixed-shares
    // branch had no zero guard, unlike the fixed-assets branch.
    // XRP case: pool value is nonzero (2,000,000) but 1 share's worth (0.5
    // drops) truncates to zero drops -> real precision loss -> tecPRECISION_LOSS.
    // IOU case: loan drew 100% of the vault and is fully impaired, so
    // AssetsTotal == LossUnrealized exactly -> pool value net of the loss is
    // zero -> zero-value withdrawal -> tesSUCCESS under fixCleanup3_4_0.
    // fixLendingProtocolV1_2 refuses it (tecPRECISION_LOSS): the vault still holds the
    // loan, which backs the share if it recovers.
    void
    testBugVaultWithdrawFixedSharesRoundsToZero(FeatureBitset features)
    {
        testcase("bug: VaultWithdraw fixed shares round down to zero assets");

        using namespace jtx;
        using namespace loan;

        bool const fixed = features[fixCleanup3_4_0];

        Env env(*this, features);

        Account const lender{"lender"};
        Account const depositorB{"depositorB"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, depositorB, borrower);
        env.close();

        // asset(n) == n drops.
        PrettyAsset const xrpAsset{xrpIssue(), 1};

        auto const broker = createVaultAndBroker(
            env,
            xrpAsset,
            lender,
            {.vaultDeposit = 1'000'000, .debtMax = 3'000'000, .coverDeposit = 1'000'000});

        Vault const v{env};
        env(v.deposit({
            .depositor = depositorB,
            .id = broker.vaultKeylet().key,
            .amount = xrpAsset(3'000'000),
        }));
        env.close();

        auto const brokerSle = env.le(broker.brokerKeylet());
        if (!BEAST_EXPECT(brokerSle))
            return;
        auto const loanKeylet =
            keylet::loan(broker.brokerID, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));

        env(set(borrower, broker.brokerID, Number{2'000'000}),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(2),
            kPaymentInterval(600),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        // Impair the loan so LossUnrealized > 0.
        advancePastDueDate(env, loanKeylet);
        env(manage(lender, loanKeylet.key, tfLoanImpair), Ter(tesSUCCESS));
        env.close();

        auto const vaultSle = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(vaultSle->at(sfLossUnrealized) > beast::kZero);

        // (AssetsTotal 4M - LossUnrealized 2M) * 1 share / 4M shares = 0.5,
        // rounds down to zero drops. fixLendingProtocolV1_2 refuses a zero payout on
        // either withdrawal branch, so it fails cleanly without fixCleanup3_4_0
        // too.
        auto const shareAsset = vaultSle->at(sfShareMPTID);
        STAmount const oneShare{MPTIssue{shareAsset}, Number(1)};

        env(v.withdraw({.depositor = lender, .id = broker.vaultKeylet().key, .amount = oneShare}),
            Ter(fixed || features[fixLendingProtocolV1_2] ? tecPRECISION_LOSS
                                                          : tecINVARIANT_FAILED));
        env.close();

        // Same bug, IOU asset. Needs a 2nd, minimal depositor: a sole
        // shareholder would waive the loss subtraction (fixCleanup3_2_0),
        // returning full value instead of zero.
        {
            Account const issuer{"issuer"};
            Account const iouLender{"iouLender"};
            Account const iouDepositorB{"iouDepositorB"};
            Account const iouBorrower{"iouBorrower"};

            env.fund(XRP(10'000'000), issuer, iouLender, iouDepositorB, iouBorrower);
            env.close();

            PrettyAsset const iouAsset = issuer[iouCurrency_];
            env(trust(iouLender, iouAsset(10'000'000)));
            env(trust(iouDepositorB, iouAsset(10'000'000)));
            env(trust(iouBorrower, iouAsset(10'000'000)));
            // iouLender funds the vault deposit and the broker's cover deposit.
            env(pay(issuer, iouLender, iouAsset(9'000'000)));
            env(pay(issuer, iouDepositorB, iouAsset(1)));
            env.close();

            // No management fee -> LossUnrealized ends up == AssetsTotal.
            auto const iouBroker = createVaultAndBroker(
                env,
                iouAsset,
                iouLender,
                {
                    .vaultDeposit = 3'999'999,
                    .debtMax = 4'000'000,
                    .coverDeposit = 4'000'000,
                    .managementFeeRate = TenthBips16{0},
                });

            env(v.deposit({
                .depositor = iouDepositorB,
                .id = iouBroker.vaultKeylet().key,
                .amount = iouAsset(1),
            }));
            env.close();

            auto const iouBrokerSle = env.le(iouBroker.brokerKeylet());
            if (!BEAST_EXPECT(iouBrokerSle))
                return;
            auto const iouLoanKeylet = keylet::loan(
                iouBroker.brokerID, SeqProxy::rawSequence(iouBrokerSle->at(sfLoanSequence)));

            // Draw the entire vault out as a single loan.
            env(set(iouBorrower, iouBroker.brokerID, Number{4'000'000}),
                Sig(sfCounterpartySignature, iouLender),
                kPaymentTotal(2),
                kPaymentInterval(600),
                Fee(env.current()->fees().base * 2),
                Ter(tesSUCCESS));
            env.close();

            advancePastDueDate(env, iouLoanKeylet);
            env(manage(iouLender, iouLoanKeylet.key, tfLoanImpair), Ter(tesSUCCESS));
            env.close();

            auto const iouVaultSle = env.le(iouBroker.vaultKeylet());
            if (!BEAST_EXPECT(iouVaultSle))
                return;
            BEAST_EXPECT(iouVaultSle->at(sfLossUnrealized) == iouVaultSle->at(sfAssetsTotal));

            auto const iouShareAsset = iouVaultSle->at(sfShareMPTID);
            STAmount const oneIouShare{MPTIssue{iouShareAsset}, Number(1)};

            auto const iouLenderBalanceBefore = env.balance(iouLender, iouAsset);
            auto const iouVaultAvailableBefore = iouVaultSle->at(sfAssetsAvailable);
            // Env::balance can't be used for shares: it resolves the issuer
            // name, and the share issuer is the vault pseudo-account, which
            // Env doesn't know.
            auto const lenderShares = [&] -> std::uint64_t {
                auto const sle = env.le(keylet::mptoken(iouShareAsset, iouLender.id()));
                return sle ? sle->at(sfMPTAmount) : 0;
            };
            auto const iouLenderSharesBefore = lenderShares();
            auto const iouIssuanceBefore = env.le(keylet::mptokenIssuance(iouShareAsset));
            if (!BEAST_EXPECT(iouIssuanceBefore))
                return;
            auto const iouSharesOutstandingBefore = iouIssuanceBefore->at(sfOutstandingAmount);
            TER expected = fixed ? TER{tesSUCCESS} : TER{tecINVARIANT_FAILED};
            if (features[fixLendingProtocolV1_2])
                expected = tecPRECISION_LOSS;
            env(v.withdraw({
                    .depositor = iouLender,
                    .id = iouBroker.vaultKeylet().key,
                    .amount = oneIouShare,
                }),
                Ter(expected));
            env.close();

            // fixLendingProtocolV1_2 refuses the burn: the share still claims part of the loan
            // should it recover.
            if (features[fixLendingProtocolV1_2])
            {
                BEAST_EXPECT(lenderShares() == iouLenderSharesBefore);
            }
            else if (fixed)
            {
                // Confirm this was a true zero-value transfer: balances
                // unchanged even though a share was burned.
                BEAST_EXPECT(env.balance(iouLender, iouAsset) == iouLenderBalanceBefore);
                BEAST_EXPECT(lenderShares() == iouLenderSharesBefore - 1);
                auto const iouIssuanceAfter = env.le(keylet::mptokenIssuance(iouShareAsset));
                if (BEAST_EXPECT(iouIssuanceAfter))
                {
                    BEAST_EXPECT(
                        iouIssuanceAfter->at(sfOutstandingAmount) ==
                        iouSharesOutstandingBefore - 1);
                }
                auto const iouVaultAfter = env.le(iouBroker.vaultKeylet());
                if (BEAST_EXPECT(iouVaultAfter))
                {
                    BEAST_EXPECT(iouVaultAfter->at(sfAssetsAvailable) == iouVaultAvailableBefore);
                }
            }
        }
    }

    // Companion to the Vault_test dust-debit tests, which use a single
    // depositor so AssetsTotal == AssetsAvailable and both debitIsNonZeroDust
    // operands in VaultWithdraw::doApply trip together. Here a loan draws
    // almost the entire vault, leaving AssetsTotal (1e7) far above
    // AssetsAvailable (100): redeeming 1 share moves 1e-10 assets, which is
    // dust against AssetsTotal but representable against AssetsAvailable, so
    // the AssetsTotal operand alone carries the rejection.
    void
    testBugVaultWithdrawDustVsAssetsTotal(FeatureBitset features)
    {
        testcase("bug: VaultWithdraw dust debit vs AssetsTotal only");

        using namespace jtx;
        using namespace loan;

        bool const fixed = features[fixCleanup3_4_0];

        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), issuer, lender, borrower);
        env.close();

        PrettyAsset const iouAsset = issuer[iouCurrency_];
        env(trust(lender, iouAsset(100'000'000)));
        env(trust(borrower, iouAsset(100'000'000)));
        env(pay(issuer, lender, iouAsset(20'000'000)));
        env.close();

        // Scale 10 so 1 share is worth 1e-10 assets against the 1e7 pool.
        auto const broker = createVaultAndBroker(
            env,
            iouAsset,
            lender,
            {
                .vaultDeposit = 10'000'000,
                .debtMax = 10'000'000,
                .coverDeposit = 1'000'000,
                .vaultScale = 10,
            });

        // Draw all but 100 units: AssetsAvailable drops to 100 while
        // AssetsTotal stays at 1e7 (the loan is still an asset of the vault).
        env(set(borrower, broker.brokerID, Number{9'999'900}),
            Sig(sfCounterpartySignature, lender),
            kPaymentTotal(2),
            kPaymentInterval(600),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultSle = env.le(broker.vaultKeylet());
        if (!BEAST_EXPECT(vaultSle))
            return;
        BEAST_EXPECT(vaultSle->at(sfAssetsTotal) == Number{10'000'000});
        BEAST_EXPECT(vaultSle->at(sfAssetsAvailable) == Number{100});

        // 1 share redeems 1e7 * 1 / 1e17 = 1e-10 assets. Subtracting that
        // from AssetsTotal needs 18 significant digits and canonicalizes
        // straight back to 1e7 (no-op), while AssetsAvailable would become
        // 99.9999999999 — perfectly representable.
        auto const shareAsset = vaultSle->at(sfShareMPTID);
        STAmount const oneShare{MPTIssue{shareAsset}, Number(1)};

        Vault const v{env};
        env(v.withdraw({.depositor = lender, .id = broker.vaultKeylet().key, .amount = oneShare}),
            Ter(fixed ? tecPRECISION_LOSS : tecINVARIANT_FAILED));
        env.close();
    }

    // A near-zero interest rate on a 100 USD loan
    // produces total interest of ~6 units at loanScale -9. Numerical error
    // in the amortization formula pushes the theoretical principal above
    // the theoretical value, producing a negative theoretical interest.
    // The payment delta then exceeds the actual outstanding interest,
    // violating XRPL_ASSERT_PARTS in computePaymentComponents.
    void
    testBugInterestDueDeltaCrash()
    {
        testcase("bug: LoanPay asserts 'interest due delta' on near-zero rate");

        using namespace jtx;
        using namespace std::chrono_literals;
        Env env(*this, all_);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();
        env(fset(issuer, asfDefaultRipple));
        env.close();

        PrettyAsset const iouAsset = issuer["USD"];
        env(trust(lender, iouAsset(1'000'000'000)));
        env(trust(borrower, iouAsset(1'000'000'000)));
        env(pay(issuer, lender, iouAsset(5'000'000)));
        env(pay(issuer, borrower, iouAsset(5'000'000)));
        env.close();

        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 1'000'000,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };

        BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender, brokerParams)};

        using namespace loan;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        Number const principalRequest{100};

        auto createJson = env.json(
            set(borrower, broker.brokerID, principalRequest),
            Fee(loanSetFee),
            Json(sfCounterpartySignature, json::ValueType::Object));

        createJson["InterestRate"] = 1;  // minimum non-zero rate
        createJson["PaymentTotal"] = 3;
        createJson["PaymentInterval"] = 600;

        auto const keylet = nextLoanKeylet(env, broker);

        createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
        env(createJson, Ter(tesSUCCESS));
        env.close();

        // For principal=100, n=3 the amortization schedule produces a
        // periodic payment ≈ 33.33 USD. We pay 35 USD, which is more than
        // one period's worth — enough for the LoanPay path to enter
        // computePaymentComponents and reach the assertion that fires
        // when the bug is present. With the fix, the tx applies cleanly.
        env(pay(borrower, keylet.key, iouAsset(35)), Ter(tesSUCCESS));
        env.close();
    }

    // ---- fixLendingProtocolV1_2 schedule: on-time payments and overpayments ----

    static constexpr std::uint32_t kThirtyDays = 30 * 24 * 60 * 60;

    struct VersionCase
    {
        char const* name;
        FeatureBitset features;
    };

    // The vault version is fixed when the vault is created; the vault keeps it
    // after fixLendingProtocolV1_2 is enabled.
    [[nodiscard]] std::vector<VersionCase>
    versionCases() const
    {
        return {
            {.name = "Legacy", .features = withoutFixedPrecision(all_)},
            {
                .name = "CashBasis",
                .features = (all_ | featureLendingProtocolV1_1) - featureLendingProtocolV1_3 -
                    fixLendingProtocolV1_2,
            },
            {
                .name = "FixedPrecision",
                .features = all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3,
            },
        };
    }

    struct LoanRow
    {
        char const* name;
        AssetType assetType = AssetType::IOU;
        Number principal;
        TenthBips32 interestRate{0};
        std::uint32_t paymentTotal = 0;
        std::uint32_t paymentInterval = kThirtyDays;
        std::optional<std::uint8_t> vaultScale = std::nullopt;
        TenthBips16 managementFeeRate{0};
        std::optional<TenthBips32> lateInterestRate = std::nullopt;
        std::optional<TenthBips32> closeInterest = std::nullopt;
        std::optional<TenthBips32> overpaymentFee = std::nullopt;
        std::optional<TenthBips32> overpaymentInterestRate = std::nullopt;
        std::uint32_t mptAssetScale = 10'000;
        // Default to twice the principal in the vault and ten times the
        // principal for the borrower.
        std::optional<Number> vaultDeposit = std::nullopt;
        std::optional<Number> borrowerFunds = std::nullopt;
        // Defaults to the interval times the payments plus two.
        std::optional<std::uint32_t> redemptionOffset = std::nullopt;
    };

    struct LoanContext
    {
        BrokerInfo broker;
        LoanParameters loanParams;
        Keylet loanKeylet;
        jtx::Account issuer;
        jtx::Account lender;
        jtx::Account borrower;
        jtx::Account pseudoAccount;
    };

    // Creates a vault under features, enables fixLendingProtocolV1_2 if
    // enableFix is set, creates the loan, funds the borrower, and runs test.
    void
    withLoan(
        FeatureBitset features,
        bool enableFix,
        LoanRow const& row,
        std::uint32_t loanFlags,
        std::function<void(jtx::Env&, LoanContext const&)> const& test)
    {
        using namespace jtx;

        Env env{*this, features};
        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        BrokerParameters brokerParams;
        brokerParams.vaultDeposit = row.vaultDeposit.value_or(row.principal * 2);
        brokerParams.mptAssetScale = row.mptAssetScale;
        brokerParams.debtMax = 0;
        brokerParams.coverRateMin = TenthBips32{0};
        brokerParams.coverDeposit = 0;
        brokerParams.coverRateLiquidation = TenthBips32{0};
        brokerParams.managementFeeRate = row.managementFeeRate;
        brokerParams.vaultScale = row.vaultScale;
        brokerParams.redemptionOffset =
            row.redemptionOffset.value_or(row.paymentInterval * (row.paymentTotal + 2));

        LoanParameters const loanParams{
            .account = lender,
            .counter = borrower,
            .principalRequest = row.principal,
            .serviceFee = 1,
            .overFee = row.overpaymentFee,
            .interest = row.interestRate,
            .lateInterest = row.lateInterestRate,
            .closeInterest = row.closeInterest,
            .overpaymentInterest = row.overpaymentInterestRate,
            .payTotal = row.paymentTotal,
            .payInterval = row.paymentInterval,
            .gracePd = 60,
            .flags = loanFlags,
        };

        auto const loan = createLoan(
            env, row.assetType, brokerParams, loanParams, issuer, lender, borrower, [&](Env& e) {
                if (enableFix && !e.current()->rules().enabled(fixLendingProtocolV1_2))
                {
                    e.enableFeature(fixLendingProtocolV1_2);
                    e.close();
                }
            });
        if (BEAST_EXPECT(loan); !loan.has_value())
            return;
        auto const& [broker, loanKeylet, pseudo] = *loan;
        env(pay(issuer, borrower, broker.asset(row.borrowerFunds.value_or(row.principal * 10))));
        env.close();
        test(
            env,
            {
                .broker = broker,
                .loanParams = loanParams,
                .loanKeylet = loanKeylet,
                .issuer = issuer,
                .lender = lender,
                .borrower = borrower,
                .pseudoAccount = pseudo,
            });
    }

    // Pays one instalment before its due date: the rounded PeriodicPayment plus
    // LoanServiceFee plus extra, in the smallest units of the asset.
    TER
    payInstalment(
        jtx::Env& env,
        LoanContext const& c,
        Number const& extra = Number{},
        std::uint32_t flags = 0)
    {
        using namespace jtx;

        auto const loan = env.le(c.loanKeylet);
        if (!BEAST_EXPECT(loan))
            return tefINTERNAL;
        Number const amount =
            roundPeriodicPayment(
                c.broker.asset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale)) +
            loan->at(sfLoanServiceFee) + extra;
        env(loan::pay(c.borrower, c.loanKeylet.key, STAmount{c.broker.asset, amount}, flags),
            Ter(std::ignore));
        TER const ter = env.ter();
        env.close();
        return ter;
    }

    void
    expectPaidOff(jtx::Env& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!BEAST_EXPECT(loan))
            return;
        BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
        BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == beast::kZero);
        BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == beast::kZero);
        BEAST_EXPECT(loan->at(sfManagementFeeOutstanding) == beast::kZero);
    }

    // The rows that exposed a last payment one unit above the rounded
    // PeriodicPayment, and the edge cases around it.
    static std::vector<LoanRow>
    scheduleRows()
    {
        return {
            {
                .name = "A: scale 8, last payment needs a unit",
                .principal = Number{190'623, -3},
                .interestRate = TenthBips32{12'000},
                .paymentTotal = 36,
                .vaultScale = 8,
                .managementFeeRate = TenthBips16{100},
            },
            {
                .name = "B: default scale",
                .principal = Number{100'000},
                .interestRate = TenthBips32{10'000},
                .paymentTotal = 24,
                .managementFeeRate = TenthBips16{100},
            },
            {
                .name = "PeriodicPayment below one unit",
                .principal = Number{6},
                .interestRate = TenthBips32{14'500},
                .paymentTotal = 16,
                .paymentInterval = 365 * 24 * 60 * 60,
                .vaultScale = 0,
            },
            {
                .name = "PeriodicPayment of 1.6 units",
                .principal = Number{4},
                .interestRate = TenthBips32{32'000},
                .paymentTotal = 3,
                .paymentInterval = 120 * 24 * 60 * 60,
                .vaultScale = 0,
            },
            {
                .name = "small loan at 100%",
                .principal = Number{1'000},
                .interestRate = TenthBips32{100'000},
                .paymentTotal = 36,
                .vaultScale = 0,
            },
            {
                .name = "16 digits",
                .principal = Number{1'234'567'890'123, -2},
                .interestRate = TenthBips32{7'500},
                .paymentTotal = 60,
                .vaultScale = 2,
                .managementFeeRate = TenthBips16{1'000},
            },
            {
                .name = "MPT",
                .assetType = AssetType::MPT,
                .principal = Number{1'000'003, -4},
                .interestRate = TenthBips32{9'000},
                .paymentTotal = 12,
                .managementFeeRate = TenthBips16{2'500},
            },
            {
                .name = "zero interest rounds to nearest",
                .principal = Number{1'001},
                .paymentTotal = 6,
                .vaultScale = 0,
            },
        };
    }

    // With fixLendingProtocolV1_2 every on-time payment brings
    // TotalValueOutstanding down to the scheduled value with one payment
    // fewer. makeLoanPayments checks each payment against the rounded
    // PeriodicPayment, the last one included.
    void
    testScheduleGuarantees()
    {
        for (auto const& version : versionCases())
        {
            for (auto const& row : scheduleRows())
            {
                testcase << "Schedule guarantees: " << version.name << " " << row.name;
                withLoan(version.features, true, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                    VerifyLoanStatus const verify(env, c.broker, c.pseudoAccount, c.loanKeylet);
                    makeLoanPayments(
                        env,
                        c.broker,
                        c.loanParams,
                        c.loanKeylet,
                        verify,
                        c.issuer,
                        c.lender,
                        c.borrower);
                });
            }
        }
    }

    // An MPT loan whose TotalValueOutstanding is close to the MPT maximum:
    // PeriodicPayment x k has 19 digits. A FixedPrecision vault does not accept
    // a deposit this large, so only Legacy and CashBasis are checked.
    void
    testMptNearMaximum()
    {
        LoanRow const row{
            .name = "MPT near maximum",
            .assetType = AssetType::MPT,
            .principal = Number{3'000'000'000'000'000'003},
            .interestRate = TenthBips32{10'000},
            .paymentTotal = 12,
            .managementFeeRate = TenthBips16{1'000},
            .mptAssetScale = 1,
            .vaultDeposit = Number{3'000'000'000'000'000'003},
            .borrowerFunds = Number{3'300'000'000'000'000'000},
        };
        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2])
                continue;
            testcase << "Schedule guarantees: " << version.name << " " << row.name;
            withLoan(version.features, true, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                VerifyLoanStatus const verify(env, c.broker, c.pseudoAccount, c.loanKeylet);
                makeLoanPayments(
                    env,
                    c.broker,
                    c.loanParams,
                    c.loanKeylet,
                    verify,
                    c.issuer,
                    c.lender,
                    c.borrower);
            });
        }
    }

    // Overpayments re-align TotalValueOutstanding to the scheduled value of the
    // new PeriodicPayment, and the rest of the loan is paid with the new
    // rounded PeriodicPayment. With fixLendingProtocolV1_2, on every vault version, the
    // value also keeps the rounding the old schedule still owed the vault, under one unit, so
    // it is the scheduled value or one unit more. On the MPT row a value one unit
    // above the schedule is what rounding the old and the new payments to whole
    // units separately would lose: the carry is rounded up once, at the end. An overpayment whose
    // carried unit leaves a value the rounded PeriodicPayment cannot clear in the payments left is
    // ignored: on the IOU row the one at payment 15 at the finer loan scale of Legacy and
    // CashBasis vaults.
    void
    testOverpaymentRealignsValue()
    {
        struct OverpaymentRow
        {
            LoanRow row;
            Number extra;
            std::vector<std::uint32_t> overpayAt;
            // The overpayment ignored when the loan's scale is finer than 10^-6, the scale of a
            // FixedPrecision IOU vault: there the carried unit leaves a value the rounded
            // PeriodicPayment cannot clear in the payments left. On Legacy and CashBasis the
            // vault's AssetsTotal sets a finer scale.
            std::optional<std::uint32_t> ignoredOnFineScale = std::nullopt;
        };
        std::vector<OverpaymentRow> const rows{
            {
                .row =
                    {
                        .name = "IOU with fee",
                        .principal = Number{100'000},
                        .interestRate = TenthBips32{10'000},
                        .paymentTotal = 24,
                        .managementFeeRate = TenthBips16{1'000},
                    },
                .extra = Number{1'234'567, -2},
                .overpayAt = {3, 9, 15, 21},
                .ignoredOnFineScale = 15,
            },
            {
                .row =
                    {
                        .name = "16 digits",
                        .principal = Number{1'234'567'890'123, -2},
                        .interestRate = TenthBips32{7'500},
                        .paymentTotal = 12,
                        .vaultScale = 2,
                        .managementFeeRate = TenthBips16{1'000},
                    },
                .extra = Number{987'654'321, -2},
                .overpayAt = {2, 5, 10},
            },
            {
                .row =
                    {
                        .name = "MPT",
                        .assetType = AssetType::MPT,
                        .principal = Number{1'000'003, -4},
                        .interestRate = TenthBips32{9'000},
                        .paymentTotal = 12,
                        .managementFeeRate = TenthBips16{2'500},
                    },
                .extra = Number{12'345},
                .overpayAt = {1, 4, 7, 10},
            },
            // Zero interest with an even number of payments: the half-even tie.
            {
                .row =
                    {
                        .name = "zero interest",
                        .principal = Number{1'001},
                        .paymentTotal = 10,
                        .vaultScale = 0,
                    },
                .extra = Number{3},
                .overpayAt = {1, 4},
            },
        };

        for (auto const& version : versionCases())
        {
            for (auto const& [row, extra, overpayAt, ignoredOnFineScale] : rows)
            {
                testcase << "Overpayment re-aligns the value: " << version.name << " " << row.name;
                withLoan(
                    version.features,
                    true,
                    row,
                    tfLoanOverpayment,
                    [&](jtx::Env& env, LoanContext const& c) {
                        Number const periodicRate =
                            loanPeriodicRate(row.interestRate, row.paymentInterval);
                        bool const keepsRounding = row.interestRate != TenthBips32{0};
                        std::uint32_t paymentsMade = 0;
                        std::uint32_t valuesAboveSchedule = 0;
                        for (std::uint32_t n = 1; n <= row.paymentTotal; ++n)
                        {
                            bool const overpay = std::ranges::find(overpayAt, n) != overpayAt.end();
                            auto const before = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(before) || before->at(sfPaymentRemaining) == 0)
                                break;
                            TER const ter = payInstalment(
                                env,
                                c,
                                overpay ? extra : Number{},
                                overpay ? tfLoanOverpayment : 0);
                            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
                            auto const after = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(after))
                                return;
                            paymentsMade +=
                                before->at(sfPaymentRemaining) - after->at(sfPaymentRemaining);
                            if (!overpay || after->at(sfPaymentRemaining) == 0)
                                continue;

                            bool const ignored =
                                before->at(sfLoanScale) < -6 && ignoredOnFineScale == n;
                            if (ignored)
                            {
                                BEAST_EXPECTS(
                                    after->at(sfPeriodicPayment) == before->at(sfPeriodicPayment),
                                    "overpayment applied at payment " + std::to_string(n));
                                continue;
                            }

                            BEAST_EXPECTS(
                                after->at(sfPeriodicPayment) < before->at(sfPeriodicPayment),
                                "overpayment ignored at payment " + std::to_string(n));
                            Number const value = after->at(sfTotalValueOutstanding);
                            Number const expected = row.interestRate == TenthBips32{0}
                                ? Number{after->at(sfPrincipalOutstanding)}
                                : scheduledValue(
                                      c.broker.asset.raw(),
                                      after->at(sfPeriodicPayment),
                                      periodicRate,
                                      after->at(sfPaymentRemaining),
                                      after->at(sfLoanScale));
                            Number const unit{1, after->at(sfLoanScale)};
                            BEAST_EXPECTS(
                                keepsRounding ? (value == expected || value == expected + unit)
                                              : value == expected,
                                "payment " + std::to_string(n) + ": value " + to_string(value) +
                                    ", scheduled " + to_string(expected));
                            if (keepsRounding && value == expected + unit)
                                ++valuesAboveSchedule;
                        }
                        BEAST_EXPECT(paymentsMade == row.paymentTotal);
                        // Some overpayment keeps a unit of rounding over the schedule.
                        BEAST_EXPECT((valuesAboveSchedule > 0) == keepsRounding);
                        expectPaidOff(env, c.loanKeylet);
                    });
            }
        }
    }

    // The smallest overpayment that applies. An MPT loan of 1,000 at 10% in 12 payments, at
    // LoanScale 0, with an OverpaymentFee and an OverpaymentInterestRate of 1% or 0%. With
    // fixLendingProtocolV1_2, on every vault version, both charges round up, so each is at
    // least one unit when its rate is above 0, and the overpayment applies only if at least one
    // unit of principal is left: it takes 3 units with both rates, 2 with one and 1 with
    // neither. One unit less is ignored: the instalment is paid, tesSUCCESS, and the borrower
    // pays only the instalment. This replaces the repro LoanPaySplitOverpaymentPenalty (FN-394),
    // whose pieces of 0.49 in fee and interest each rounded to 0. Without the fix, on a CashBasis
    // loan, both charges round to 0, so any overpayment applies and the broker gets no fee.
    void
    testOverpaymentMinimum()
    {
        struct Rates
        {
            char const* name;
            TenthBips32 fee;
            TenthBips32 interest;
            std::int64_t minimum;
        };
        std::vector<Rates> const rates{
            {
                .name = "fee and interest",
                .fee = TenthBips32{1'000},
                .interest = TenthBips32{1'000},
                .minimum = 3,
            },
            {
                .name = "fee",
                .fee = TenthBips32{1'000},
                .interest = TenthBips32{0},
                .minimum = 2,
            },
            {
                .name = "interest",
                .fee = TenthBips32{0},
                .interest = TenthBips32{1'000},
                .minimum = 2,
            },
            {
                .name = "no rates",
                .fee = TenthBips32{0},
                .interest = TenthBips32{0},
                .minimum = 1,
            },
        };

        // Every vault version with the fix, and CashBasis without it.
        std::vector<std::pair<VersionCase, bool>> cases;
        for (auto const& version : versionCases())
            cases.emplace_back(version, true);
        cases.emplace_back(versionCases()[1], false);

        for (auto const& [version, fixEnabled] : cases)
        {
            for (auto const& r : rates)
            {
                LoanRow const row{
                    .name = r.name,
                    .assetType = AssetType::MPT,
                    .principal = Number{1'000},
                    .interestRate = TenthBips32{10'000},
                    .paymentTotal = 12,
                    .overpaymentFee = r.fee,
                    .overpaymentInterestRate = r.interest,
                    .mptAssetScale = 1,
                };
                for (std::int64_t const extra : {r.minimum - 1, r.minimum})
                {
                    if (extra == 0)
                        continue;
                    testcase << "Smallest overpayment: " << version.name
                             << (fixEnabled ? "" : " without the fix") << ", " << r.name
                             << ", overpaying " << extra;
                    withLoan(
                        version.features,
                        fixEnabled,
                        row,
                        tfLoanOverpayment,
                        [&](jtx::Env& env, LoanContext const& c) {
                            Asset const asset = c.broker.asset.raw();
                            auto const before = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(before))
                                return;
                            BEAST_EXPECT(before->at(sfLoanScale) == 0);
                            Number const instalment =
                                roundPeriodicPayment(
                                    asset, before->at(sfPeriodicPayment), before->at(sfLoanScale)) +
                                before->at(sfLoanServiceFee);
                            Number const borrowerBefore = env.balance(c.borrower, asset).value();
                            Number const ownerBefore = env.balance(c.lender, asset).value();

                            TER const ter = payInstalment(env, c, Number{extra}, tfLoanOverpayment);
                            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
                            auto const after = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(after))
                                return;

                            BEAST_EXPECT(
                                env.current()->rules().enabled(fixLendingProtocolV1_2) ==
                                fixEnabled);
                            bool const applies = !fixEnabled || extra == r.minimum;
                            BEAST_EXPECTS(
                                (after->at(sfPeriodicPayment) < before->at(sfPeriodicPayment)) ==
                                    applies,
                                applies ? "overpayment ignored" : "overpayment applied");
                            Number const paid =
                                borrowerBefore - env.balance(c.borrower, asset).value();
                            BEAST_EXPECT(paid == instalment + (applies ? extra : 0));
                            // The broker gets the service fee and, when the overpayment
                            // applies with the fix, the OverpaymentFee of one unit.
                            Number const feeCharged =
                                applies && fixEnabled && r.fee != TenthBips32{0} ? 1 : 0;
                            BEAST_EXPECT(
                                env.balance(c.lender, asset).value() - ownerBefore ==
                                before->at(sfLoanServiceFee) + feeCharged);
                        });
                }
            }
        }
    }

    // Without fixLendingProtocolV1_2 the parts are rounded separately: the second
    // payment of the 16-digit loan is one unit below floor(PeriodicPayment),
    // and a fifth overpayment leaves the value one unit off the schedule.
    void
    testWithoutAmendment()
    {
        LoanRow const schedule{
            .name = "16 digits",
            .principal = Number{1'234'567'890'123, -2},
            .interestRate = TenthBips32{7'500},
            .paymentTotal = 60,
            .vaultScale = 2,
            .managementFeeRate = TenthBips16{1'000},
        };
        LoanRow const overpayment{
            .name = "16 digits",
            .principal = Number{1'234'567'890'123, -2},
            .interestRate = TenthBips32{7'500},
            .paymentTotal = 12,
            .managementFeeRate = TenthBips16{1'000},
        };

        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2])
                continue;

            testcase << "Without fixLendingProtocolV1_2: " << version.name;
            withLoan(
                version.features, false, schedule, 0, [&](jtx::Env& env, LoanContext const& c) {
                    auto const loan = env.le(c.loanKeylet);
                    std::int32_t const scale = loan->at(sfLoanScale);
                    Number const floorPayment = roundToAsset(
                        c.broker.asset.raw(),
                        loan->at(sfPeriodicPayment),
                        scale,
                        Number::RoundingMode::Downward);
                    BEAST_EXPECT(scale == -5);
                    BEAST_EXPECT((floorPayment == Number{24'677'978'511'038, -5}));

                    auto const valueDrop = [&] {
                        Number const before = env.le(c.loanKeylet)->at(sfTotalValueOutstanding);
                        BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                        return before - Number{env.le(c.loanKeylet)->at(sfTotalValueOutstanding)};
                    };
                    valueDrop();
                    BEAST_EXPECT((valueDrop() == Number{24'677'978'511'037, -5}));
                });

            withLoan(
                version.features,
                false,
                overpayment,
                tfLoanOverpayment,
                [&](jtx::Env& env, LoanContext const& c) {
                    Number const periodicRate =
                        loanPeriodicRate(overpayment.interestRate, overpayment.paymentInterval);
                    for (int n = 0; n < 6; ++n)
                    {
                        BEAST_EXPECT(
                            payInstalment(env, c, Number{987'654'321, -2}, tfLoanOverpayment) ==
                            tesSUCCESS);
                        auto const after = env.le(c.loanKeylet);
                        Number const scheduled = scheduledValue(
                            c.broker.asset.raw(),
                            after->at(sfPeriodicPayment),
                            periodicRate,
                            after->at(sfPaymentRemaining),
                            after->at(sfLoanScale));
                        Number const value = after->at(sfTotalValueOutstanding);
                        if (n == 4)
                        {
                            BEAST_EXPECT((value == Number{745'286'042'818'614, -5}));
                            BEAST_EXPECT((scheduled == Number{745'286'042'818'615, -5}));
                        }
                        else
                        {
                            BEAST_EXPECT(value == scheduled);
                        }
                    }
                });
        }
    }

    // A loan created without fixLendingProtocolV1_2 that carries one unit above
    // its rounded schedule after payment 10. The amendment is then enabled and
    // the rest of the loan is paid with and without an overpayment.
    void
    testUpgrade()
    {
        LoanRow const row{
            .name = "carried unit",
            .principal = Number{1'234'567'890'123, -2},
            .interestRate = TenthBips32{100'000},
            .paymentTotal = 12,
            .managementFeeRate = TenthBips16{1'000},
        };
        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2])
                continue;
            for (bool const overpay : {false, true})
            {
                testcase << "Loan created before fixLendingProtocolV1_2: " << version.name
                         << (overpay ? ", with an overpayment" : "");
                withLoan(
                    version.features,
                    false,
                    row,
                    tfLoanOverpayment,
                    [&](jtx::Env& env, LoanContext const& c) {
                        auto const excess = [&] {
                            auto const loan = env.le(c.loanKeylet);
                            return Number{loan->at(sfTotalValueOutstanding)} -
                                roundPeriodicPayment(
                                    c.broker.asset.raw(),
                                    loan->at(sfPeriodicPayment),
                                    loan->at(sfLoanScale)) *
                                loan->at(sfPaymentRemaining);
                        };
                        for (int n = 1; n <= 10; ++n)
                            BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                        Number const unit{1, -5};
                        BEAST_EXPECT(excess() == unit);

                        env.enableFeature(fixLendingProtocolV1_2);
                        env.close();

                        if (!overpay)
                        {
                            // There is no room to absorb the unit: the last
                            // payment needs one unit more, as before.
                            BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                            BEAST_EXPECT(excess() == unit);
                            BEAST_EXPECT(payInstalment(env, c) == tecINSUFFICIENT_PAYMENT);
                            BEAST_EXPECT(payInstalment(env, c, unit) == tesSUCCESS);
                        }
                        else
                        {
                            // The first accepted overpayment keeps the unit: the new value
                            // carries the rounding the old one held, so the last payment
                            // still needs one unit more.
                            BEAST_EXPECT(
                                payInstalment(env, c, Number{1'234'567, -2}, tfLoanOverpayment) ==
                                tesSUCCESS);
                            BEAST_EXPECT(excess() == unit);
                            BEAST_EXPECT(payInstalment(env, c) == tecINSUFFICIENT_PAYMENT);
                            BEAST_EXPECT(payInstalment(env, c, unit) == tesSUCCESS);
                        }
                        expectPaidOff(env, c.loanKeylet);
                    });
            }
        }
    }

    // LoanPayZeroValueInstalment's loan, 6 at 14.5% in 16 yearly instalments with a 10%
    // management fee, paid on time to the end under fixLendingProtocolV1_2. On every vault
    // version the fee left after each instalment rounds up only while that leaves room for
    // principal, so every instalment but the last leaves principal outstanding.
    // LoanPayZeroValueInstalment pins the split on a FixedPrecision vault. On Legacy and CashBasis
    // loans (LoanScale -9) the first instalment pays 0.086999999 of fee and the last 0.012443223,
    // where rounding the fee left down would pay 0.087 and 0.012443222.
    void
    testScheduledFeeOnEveryVersion()
    {
        LoanRow const row{
            .name = "6 in 16 yearly instalments",
            .principal = Number{6},
            .interestRate = TenthBips32{14'500},
            .paymentTotal = 16,
            .paymentInterval = 365 * 24 * 60 * 60,
            .vaultScale = 0,
            .managementFeeRate = TenthBips16{10'000},
            .vaultDeposit = Number{1'000'000},
        };

        for (auto const& version : versionCases())
        {
            testcase << "Management fee left after each instalment: " << version.name;
            withLoan(version.features, true, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                std::vector<Number> feeParts;
                while (env.le(c.loanKeylet)->at(sfPaymentRemaining) > 0)
                {
                    auto const before = env.le(c.loanKeylet);
                    if (!BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS))
                        return;
                    auto const after = env.le(c.loanKeylet);
                    feeParts.push_back(
                        before->at(sfManagementFeeOutstanding) -
                        after->at(sfManagementFeeOutstanding));
                    if (after->at(sfPaymentRemaining) > 0)
                        BEAST_EXPECT(after->at(sfPrincipalOutstanding) > beast::kZero);
                }
                expectPaidOff(env, c.loanKeylet);
                if (getVaultVersion(env.le(c.broker.vaultKeylet())) !=
                        VaultVersion::FixedPrecision &&
                    BEAST_EXPECT(feeParts.size() == row.paymentTotal))
                {
                    BEAST_EXPECTS(
                        feeParts.front() == Number(86'999'999, -9), to_string(feeParts.front()));
                    BEAST_EXPECTS(
                        feeParts.back() == Number(12'443'223, -9), to_string(feeParts.back()));
                }
            });
        }
    }

    // An MPT loan of 2 at 45.5% in 12 yearly instalments, with a management fee rate of 10%. Its
    // PeriodicPayment is below one unit and its management fee is one unit.
    static LoanRow
    feeOnlyRow()
    {
        return LoanRow{
            .name = "fee-only instalment",
            .assetType = AssetType::MPT,
            .principal = Number{2},
            .interestRate = TenthBips32{45'500},
            .paymentTotal = 12,
            .paymentInterval = 365 * 24 * 60 * 60,
            .managementFeeRate = TenthBips16{10'000},
            .mptAssetScale = 1,
            .vaultDeposit = Number{1'000},
            .borrowerFunds = Number{1'000},
        };
    }

    // An MPT loan whose PeriodicPayment is below one unit and whose management
    // fee is one unit, so one instalment is all management fee. Without
    // fixLendingProtocolV1_2 that instalment (the ninth) is rejected and the loan
    // can only default. With it the eleventh instalment is fee-only: the fee left after
    // an instalment rounds up while that stays below the value left, so the fee is paid
    // late. The borrower pays the fee, and the vault, owed nothing, receives nothing.
    void
    testFeeOnlyInstalment()
    {
        LoanRow const row = feeOnlyRow();

        struct Instalment
        {
            TER ter;
            Number value;
            Number managementFee;
            Number vaultCredit;
            Number debtTotalDrop;
        };

        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2])
                continue;
            for (bool const enableFix : {false, true})
            {
                testcase << "Fee-only instalment: " << version.name
                         << (enableFix ? ", with" : ", without") << " fixLendingProtocolV1_2";
                withLoan(
                    version.features, enableFix, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                        auto const assetsAvailable = [&] {
                            return Number{env.le(c.broker.vaultKeylet())->at(sfAssetsAvailable)};
                        };
                        auto const debtTotal = [&] {
                            return Number{env.le(c.broker.brokerKeylet())->at(sfDebtTotal)};
                        };
                        auto const payNext = [&] {
                            auto const before = env.le(c.loanKeylet);
                            Number const availableBefore = assetsAvailable();
                            Number const debtTotalBefore = debtTotal();
                            TER const ter = payInstalment(env, c);
                            auto const after = env.le(c.loanKeylet);
                            return Instalment{
                                .ter = ter,
                                .value = before->at(sfTotalValueOutstanding) -
                                    after->at(sfTotalValueOutstanding),
                                .managementFee = before->at(sfManagementFeeOutstanding) -
                                    after->at(sfManagementFeeOutstanding),
                                .vaultCredit = assetsAvailable() - availableBefore,
                                .debtTotalDrop = debtTotalBefore - debtTotal(),
                            };
                        };
                        // An instalment that credits the vault nothing leaves DebtTotal alone.
                        auto const expectInstalment = [&](Instalment const& paid,
                                                          TER ter,
                                                          int value,
                                                          int managementFee,
                                                          int vaultCredit) {
                            BEAST_EXPECT(paid.ter == ter);
                            BEAST_EXPECT(paid.value == value);
                            BEAST_EXPECT(paid.managementFee == managementFee);
                            BEAST_EXPECT(paid.vaultCredit == vaultCredit);
                            if (vaultCredit == 0)
                                BEAST_EXPECT(paid.debtTotalDrop == 0);
                        };

                        auto const loan = env.le(c.loanKeylet);
                        BEAST_EXPECT(loan->at(sfLoanScale) == 0);
                        BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == 12);
                        BEAST_EXPECT(loan->at(sfManagementFeeOutstanding) == 1);

                        if (!enableFix)
                        {
                            for (int n = 1; n <= 8; ++n)
                                expectInstalment(payNext(), tesSUCCESS, 1, 0, 1);
                            expectInstalment(payNext(), tecPRECISION_LOSS, 0, 0, 0);
                            BEAST_EXPECT(env.le(c.loanKeylet)->at(sfPaymentRemaining) == 4);
                            return;
                        }

                        for (int n = 1; n <= 10; ++n)
                            expectInstalment(payNext(), tesSUCCESS, 1, 0, 1);
                        expectInstalment(payNext(), tesSUCCESS, 1, 1, 0);
                        expectInstalment(payNext(), tesSUCCESS, 1, 0, 1);
                        expectPaidOff(env, c.loanKeylet);
                    });
            }
        }
    }

    // A vault version, and when fixLendingProtocolV1_2 is enabled for the loan. Only a
    // FixedPrecision vault under the fix charges each overdue second once (newFormula); otherwise
    // the whole principal is charged from each due date. A Legacy or CashBasis vault keeps its
    // version, and the old formula, after the fix. enableFixAfterVault enables the fix after the
    // vault is created and before the loan; enableFixAfterLoan enables it after the loan is made
    // and before its first late payment.
    struct LateInterestCase
    {
        char const* name;
        FeatureBitset features;
        VaultVersion vaultVersion = VaultVersion::FixedPrecision;
        bool newFormula = false;
        bool enableFixAfterVault = false;
        bool enableFixAfterLoan = false;
    };

    [[nodiscard]] std::vector<LateInterestCase>
    lateInterestCases() const
    {
        auto const versions = versionCases();
        FeatureBitset const legacy = versions[0].features;
        FeatureBitset const cashBasis = versions[1].features;
        FeatureBitset const fixedPrecision = versions[2].features;
        return {
            {.name = "without the fix", .features = fixedPrecisionAsIn350(fixedPrecision)},
            {.name = "with the fix", .features = fixedPrecision, .newFormula = true},
            {
                .name = "with the fix enabled after the loan",
                .features = fixedPrecisionAsIn350(fixedPrecision),
                .newFormula = true,
                .enableFixAfterLoan = true,
            },
            {
                .name = "Legacy vault, with the fix enabled after the vault",
                .features = legacy,
                .vaultVersion = VaultVersion::Legacy,
                .enableFixAfterVault = true,
            },
            {
                .name = "Legacy vault, with the fix enabled after the loan",
                .features = legacy,
                .vaultVersion = VaultVersion::Legacy,
                .enableFixAfterLoan = true,
            },
            {
                .name = "CashBasis vault, with the fix enabled after the vault",
                .features = cashBasis,
                .vaultVersion = VaultVersion::CashBasis,
                .enableFixAfterVault = true,
            },
            {
                .name = "CashBasis vault, with the fix enabled after the loan",
                .features = cashBasis,
                .vaultVersion = VaultVersion::CashBasis,
                .enableFixAfterLoan = true,
            },
        };
    }

    // Runs test on a loan of row made for version, so that a loan made before
    // fixLendingProtocolV1_2 gets it before its first late payment.
    void
    withLateLoan(
        LateInterestCase const& version,
        LoanRow const& row,
        std::function<void(jtx::Env&, LoanContext const&)> const& test)
    {
        withLoan(
            version.features,
            version.enableFixAfterVault,
            row,
            0,
            [&](jtx::Env& env, LoanContext const& c) {
                BEAST_EXPECT(
                    getVaultVersion(env.le(c.broker.vaultKeylet())) == version.vaultVersion);
                if (version.enableFixAfterLoan)
                {
                    BEAST_EXPECT(!env.current()->rules().enabled(fixLendingProtocolV1_2));
                    env.enableFeature(fixLendingProtocolV1_2);
                    env.close();
                }
                test(env, c);
            });
    }

    struct LatePayment
    {
        TER ter = tesSUCCESS;
        // What the vault got beyond the principal and scheduled interest the payment repaid: the
        // late interest, net of the broker's management fee share.
        Number lateInterest{};
        Number principalBefore{};
        Number principalRepaid{};
    };

    // Submits one late payment of amount in the open ledger, without closing it, and measures the
    // late interest it charged.
    LatePayment
    payLate(jtx::Env& env, LoanContext const& c, Number const& amount)
    {
        using namespace jtx;

        LatePayment result;
        auto const vaultBefore = env.le(c.broker.vaultKeylet());
        auto const before = env.le(c.loanKeylet);
        if (!BEAST_EXPECT(vaultBefore && before))
            return result;
        result.principalBefore = before->at(sfPrincipalOutstanding);

        env(loan::pay(
                c.borrower, c.loanKeylet.key, STAmount{c.broker.asset, amount}, tfLoanLatePayment),
            Ter(std::ignore));
        result.ter = env.ter();

        auto const vaultAfter = env.le(c.broker.vaultKeylet());
        auto const after = env.le(c.loanKeylet);
        if (!BEAST_EXPECT(vaultAfter && after))
            return result;
        result.principalRepaid = result.principalBefore - after->at(sfPrincipalOutstanding);
        // Principal plus scheduled interest: the drop in value less the drop in management fee.
        Number const scheduled =
            (before->at(sfTotalValueOutstanding) - after->at(sfTotalValueOutstanding)) -
            (before->at(sfManagementFeeOutstanding) - after->at(sfManagementFeeOutstanding));
        result.lateInterest = Number{vaultAfter->at(sfAssetsAvailable)} -
            vaultBefore->at(sfAssetsAvailable) - scheduled;
        return result;
    }

    // The smallest late interest. An MPT loan of 1,000 at 10% in 12 payments, at LoanScale 0,
    // paid ten seconds after its first due date. With a LateInterestRate of 1% the raw late
    // interest is 1,000 x 1% x 10 / 365 days, a few millionths of a unit. With the fix it rounds
    // up to one unit on every vault version; without it, it rounds to 0. A LateInterestRate of 0
    // charges nothing either way.
    void
    testLateInterestMinimum()
    {
        for (auto const& version : lateInterestCases())
        {
            for (TenthBips32 const rate : {TenthBips32{1'000}, TenthBips32{0}})
            {
                testcase << "Smallest late interest: " << version.name << ", LateInterestRate "
                         << rate.value();
                LoanRow const row{
                    .name = "smallest late interest",
                    .assetType = AssetType::MPT,
                    .principal = Number{1'000},
                    .interestRate = TenthBips32{10'000},
                    .paymentTotal = 12,
                    .lateInterestRate = rate,
                    .mptAssetScale = 1,
                };
                withLateLoan(version, row, [&](jtx::Env& env, LoanContext const& c) {
                    auto const loan = env.le(c.loanKeylet);
                    if (!BEAST_EXPECT(loan))
                        return;
                    BEAST_EXPECT(loan->at(sfLoanScale) == 0);
                    std::uint32_t const dueDate = loan->at(sfNextPaymentDueDate);
                    env.close(NetClock::time_point{NetClock::duration{dueDate + 10}});
                    // The instalment, its service fee and one unit for the late interest.
                    Number const amount = roundPeriodicPayment(
                                              c.broker.asset.raw(),
                                              loan->at(sfPeriodicPayment),
                                              loan->at(sfLoanScale)) +
                        loan->at(sfLoanServiceFee) + 1;
                    LatePayment const paid = payLate(env, c, amount);
                    BEAST_EXPECTS(paid.ter == tesSUCCESS, transToken(paid.ter));
                    bool const roundsUp = env.current()->rules().enabled(fixLendingProtocolV1_2);
                    Number const expected = roundsUp && rate != TenthBips32{0} ? 1 : 0;
                    BEAST_EXPECTS(
                        paid.lateInterest == expected, "charged " + to_string(paid.lateInterest));
                    env.close();
                });
            }
        }
    }

    // Late interest that is a whole unit is charged as that unit. An MPT loan of 365 at LoanScale
    // 0 with a LateInterestRate of 100%, paid one day after its first due date: 365 x 100% x 1 day
    // / 365 days = 1. The daily rate is not exact in 19 digits; rounding it up made the interest
    // 1.000000000000000001, charged as 2. The late interest is computed rounding down and only the
    // result rounds up, so it is 1 on every vault version.
    void
    testLateInterestExactUnit()
    {
        for (auto const& version : lateInterestCases())
        {
            testcase << "Late interest of exactly one unit: " << version.name;
            LoanRow const row{
                .name = "late interest of exactly one unit",
                .assetType = AssetType::MPT,
                .principal = Number{365},
                .interestRate = TenthBips32{10'000},
                .paymentTotal = 12,
                .lateInterestRate = TenthBips32{100'000},
                .mptAssetScale = 1,
            };
            withLateLoan(version, row, [&](jtx::Env& env, LoanContext const& c) {
                auto const loan = env.le(c.loanKeylet);
                if (!BEAST_EXPECT(loan))
                    return;
                BEAST_EXPECT(loan->at(sfLoanScale) == 0);
                BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == Number{365});
                std::uint32_t const dueDate = loan->at(sfNextPaymentDueDate);
                // The close adds 10 seconds; the payment is exactly one day late.
                std::uint32_t const day = 24 * 60 * 60;
                env.close(NetClock::time_point{NetClock::duration{dueDate + day - 10}});
                BEAST_EXPECT(
                    env.current()->parentCloseTime().time_since_epoch().count() == dueDate + day);
                // The instalment, its service fee and one unit for the late interest.
                Number const amount =
                    roundPeriodicPayment(
                        c.broker.asset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale)) +
                    loan->at(sfLoanServiceFee) + 1;
                LatePayment const paid = payLate(env, c, amount);
                BEAST_EXPECTS(paid.ter == tesSUCCESS, transToken(paid.ter));
                BEAST_EXPECTS(paid.lateInterest == 1, "charged " + to_string(paid.lateInterest));
                env.close();
            });
        }
    }

    // Several overdue instalments paid in one catch-up (FN-475). A loan of 1,200 at 0% in 12
    // monthly instalments of 100, with a LateInterestRate of 12%. Each step closes the ledger the
    // given number of seconds after the first due date and pays that many instalments late in
    // the next ledger. Day 0 is the first due date; the close times add a few seconds:
    // - Three paid on day 61. Charging the whole principal from each due date gives
    //   1,200 x 61 days + 1,100 x 31 days + 1,000 x 1 day = 35.6. Once per overdue second it is
    //   1,200 x 61 days = 24.07: 1,200 x 30 days + 100 x 31 days = 12.85, 1,100 x 30 days + 100 x
    //   1 day = 10.88, then 1,000 x 1 day = 0.33, each pinned.
    // - One paid on day 45, then two on day 61: 1,200 x 45 days + 1,100 x 16 days = 23.54 once
    //   per overdue second; 29.29 from each due date.
    // - Two paid on day 45, which brings the loan up to date, then the third on day 63, three
    //   days after its due date: 1,200 x 45 days + 1,000 x 3 days = 18.74 once per overdue
    //   second; 24.16 from each due date.
    // With the fix each payment's late interest rounds up. The totals are pinned. Late interest
    // is not part of the schedule: after each payment the loan's principal, value and next due
    // date are the schedule's, whatever the formula. A Legacy or CashBasis vault charges from each
    // due date with or without the fix. Its loan has a finer LoanScale than the FixedPrecision
    // vault's, so its totals keep more digits, including the 10 seconds each close time adds.
    void
    testLateInterestCatchUp()
    {
        std::uint32_t const day = 24 * 60 * 60;
        struct Step
        {
            std::uint32_t secondsAfterFirstDue;
            int payments;
        };
        struct Schedule
        {
            char const* name;
            std::vector<Step> steps;
            // The late interest of all the payments, charged from each due date and once per
            // overdue second.
            Number fromEachDueDate;
            Number oncePerSecond;
            // What each payment charges once per overdue second, where pinned.
            std::vector<Number> eachOncePerSecond;
            // Charged from each due date on a Legacy or CashBasis vault.
            Number fromEachDueDateOlderVault;
        };
        std::vector<Schedule> const schedules{
            {
                .name = "three on day 61",
                .steps =
                    {
                        {.secondsAfterFirstDue = 61 * day, .payments = 3},
                    },
                .fromEachDueDate = Number{35'605'605, -6},
                .oncePerSecond = Number{24'065'801, -6},
                .eachOncePerSecond =
                    {Number{12'854'799, -6}, Number{10'882'196, -6}, Number{328'806, -6}},
                .fromEachDueDateOlderVault = Number{35'605'605'022'833, -12},
            },
            {
                .name = "one on day 45, two on day 61",
                .steps =
                    {
                        {.secondsAfterFirstDue = 45 * day, .payments = 1},
                        {.secondsAfterFirstDue = 61 * day, .payments = 2},
                    },
                .fromEachDueDate = Number{29'293'276, -6},
                .oncePerSecond = Number{23'539'773, -6},
                .eachOncePerSecond = {},
                .fromEachDueDateOlderVault = Number{29'293'276'255'710, -12},
            },
            {
                .name = "two on day 45, one on day 63",
                .steps =
                    {
                        {.secondsAfterFirstDue = 45 * day, .payments = 2},
                        {.secondsAfterFirstDue = 63 * day, .payments = 1},
                    },
                .fromEachDueDate = Number{24'164'508, -6},
                .oncePerSecond = Number{18'739'811, -6},
                .eachOncePerSecond = {},
                .fromEachDueDateOlderVault = Number{24'164'509'132'421, -12},
            },
        };
        LoanRow const row{
            .name = "1,200 in 12 instalments",
            .principal = Number{1'200},
            .paymentTotal = 12,
            .lateInterestRate = TenthBips32{12'000},
        };

        for (auto const& version : lateInterestCases())
        {
            for (auto const& schedule : schedules)
            {
                testcase << "Late interest of a catch-up, " << schedule.name << ": "
                         << version.name;
                withLateLoan(version, row, [&](jtx::Env& env, LoanContext const& c) {
                    std::uint32_t const firstDue = env.le(c.loanKeylet)->at(sfNextPaymentDueDate);
                    Number total{0};
                    std::vector<Number> charged;
                    int payments = 0;
                    for (auto const& step : schedule.steps)
                    {
                        env.close(
                            NetClock::time_point{
                                NetClock::duration{firstDue + step.secondsAfterFirstDue}});
                        for (int n = 0; n < step.payments; ++n)
                        {
                            LatePayment const paid = payLate(env, c, Number{200});
                            ++payments;
                            BEAST_EXPECTS(
                                paid.ter == tesSUCCESS,
                                "payment " + std::to_string(payments) + " returned " +
                                    transToken(paid.ter));
                            BEAST_EXPECT(paid.principalRepaid == Number{100});
                            auto const loan = env.le(c.loanKeylet);
                            Number const principalLeft = Number{1'200 - (100 * payments)};
                            BEAST_EXPECT(loan->at(sfPrincipalOutstanding) == principalLeft);
                            BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == principalLeft);
                            BEAST_EXPECT(
                                loan->at(sfNextPaymentDueDate) ==
                                firstDue +
                                    (static_cast<std::uint32_t>(payments) * row.paymentInterval));
                            total += paid.lateInterest;
                            charged.push_back(paid.lateInterest);
                        }
                        env.close();
                    }
                    Number expected = schedule.fromEachDueDateOlderVault;
                    if (version.newFormula)
                    {
                        expected = schedule.oncePerSecond;
                    }
                    else if (version.vaultVersion == VaultVersion::FixedPrecision)
                    {
                        expected = schedule.fromEachDueDate;
                    }
                    BEAST_EXPECTS(
                        total == expected,
                        "late interest " + to_string(total) + ", expected " + to_string(expected));
                    if (version.newFormula && !schedule.eachOncePerSecond.empty())
                        BEAST_EXPECT(charged == schedule.eachOncePerSecond);
                });
            }
        }
    }

    // The final instalment of a loan, paid 75 days late. It repays the whole principal, so with
    // or without the fix it pays late interest on all of it for every overdue second,
    // 500 x 12% x 75 / 365 = 12.33. With the fix it rounds up: 12.328787, not 12.328786. The
    // loan on a Legacy or CashBasis vault has a finer LoanScale and keeps the 10 seconds the close
    // time adds: 12.328786149163.
    void
    testLateFinalInstalment()
    {
        std::uint32_t const day = 24 * 60 * 60;
        LoanRow const row{
            .name = "final instalment",
            .principal = Number{1'000},
            .paymentTotal = 2,
            .lateInterestRate = TenthBips32{12'000},
        };

        for (auto const& version : lateInterestCases())
        {
            testcase << "Late interest of a final instalment: " << version.name;
            withLateLoan(version, row, [&](jtx::Env& env, LoanContext const& c) {
                BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                std::uint32_t const dueDate = env.le(c.loanKeylet)->at(sfNextPaymentDueDate);
                env.close(NetClock::time_point{NetClock::duration{dueDate + (75 * day)}});
                LatePayment const paid = payLate(env, c, Number{1'000});
                BEAST_EXPECT(paid.ter == tesSUCCESS);
                BEAST_EXPECT(paid.principalRepaid == paid.principalBefore);
                Number const expected = [&] {
                    if (version.vaultVersion != VaultVersion::FixedPrecision)
                        return Number(12'328'786'149'163, -12);
                    return version.newFormula ? Number(12'328'787, -6) : Number(12'328'786, -6);
                }();
                BEAST_EXPECTS(
                    paid.lateInterest == expected, "charged " + to_string(paid.lateInterest));
                env.close();
                expectPaidOff(env, c.loanKeylet);
            });
        }
    }

    // testFeeOnlyInstalment's loan with a LateInterestRate of 100%. Its first instalment repays
    // no principal: with the fix the fee left after an instalment rounds up, so that instalment is
    // all interest. Only the FixedPrecision cases run: they charge each overdue second once. The
    // borrower pays the first three instalments in one ledger, 2.5 years after the first due date.
    // The 2 of principal is outstanding for all of that time, so once per overdue second the late
    // interest is 2 x 100% x 2.5 = 5. The first payment charges one year on the 2 (it repays none
    // of it); the second charges a year on the 2 and half a year on the principal it repays; the
    // third charges the half year left on the rest. The close times add a few seconds, and each
    // payment's late interest rounds up, so the third charges 2, not 1: 2, 2 and 2. The time the
    // first payment does not charge is charged by the next ones. A Legacy or CashBasis vault
    // charges the whole principal from each due date, with the fix too: 2 x 2.5, 2 x 1.5 and 1,
    // each a few seconds more, rounded up to 6, 4 and 2. The broker's 10% share of the late
    // interest rounds down to 0 at LoanScale 0.
    void
    testNoPrincipalInstalmentPaidLate()
    {
        LoanRow row = feeOnlyRow();
        row.lateInterestRate = TenthBips32{100'000};

        for (auto const& version : lateInterestCases())
        {
            // Without the fix this instalment is rejected.
            if (!version.features[fixLendingProtocolV1_2] && !version.enableFixAfterVault &&
                !version.enableFixAfterLoan)
                continue;
            testcase << "Late interest of an instalment that repays no principal: " << version.name;
            withLateLoan(version, row, [&](jtx::Env& env, LoanContext const& c) {
                auto const before = env.le(c.loanKeylet);
                std::uint32_t const dueDate = before->at(sfNextPaymentDueDate);
                std::uint32_t const interval = before->at(sfPaymentInterval);
                env.close(
                    NetClock::time_point{
                        NetClock::duration{dueDate + (2 * interval) + (interval / 2)}});

                std::vector<Number> charged;
                LatePayment const first = payLate(env, c, Number{10});
                BEAST_EXPECT(first.ter == tesSUCCESS);
                charged.push_back(first.lateInterest);
                auto const afterFirst = env.le(c.loanKeylet);
                // The instalment is all interest: no principal and no fee.
                BEAST_EXPECT(first.principalRepaid == beast::kZero);
                BEAST_EXPECT(
                    before->at(sfManagementFeeOutstanding) ==
                    afterFirst->at(sfManagementFeeOutstanding));
                for (int n = 2; n <= 3; ++n)
                {
                    LatePayment const paid = payLate(env, c, Number{10});
                    BEAST_EXPECT(paid.ter == tesSUCCESS);
                    charged.push_back(paid.lateInterest);
                }
                env.close();

                std::vector<Number> const expected = version.newFormula
                    ? std::vector<Number>{2, 2, 2}
                    : std::vector<Number>{6, 4, 2};
                BEAST_EXPECTS(
                    charged == expected,
                    "charged " + to_string(charged[0]) + ", " + to_string(charged[1]) + ", " +
                        to_string(charged[2]));
            });
        }
    }

    // The amount by which a payment lowered TotalValueOutstanding, and the
    // floor and the ceiling of the PeriodicPayment it was made under.
    struct ValueDrop
    {
        Number drop{};
        Number floorPayment{};
        Number roundedPayment{};
        Number unit{};
    };

    // Pays one instalment, late if requested, and reports how much it lowered
    // TotalValueOutstanding.
    std::pair<TER, ValueDrop>
    payAndMeasure(jtx::Env& env, LoanContext const& c, bool late)
    {
        using namespace jtx;

        auto const before = env.le(c.loanKeylet);
        if (!BEAST_EXPECT(before))
            return {tefINTERNAL, ValueDrop{}};
        Asset const asset = c.broker.asset.raw();
        std::int32_t const scale = before->at(sfLoanScale);
        Number const periodicPayment = before->at(sfPeriodicPayment);
        ValueDrop result{
            .floorPayment =
                roundToAsset(asset, periodicPayment, scale, Number::RoundingMode::Downward),
            .roundedPayment = roundPeriodicPayment(asset, periodicPayment, scale),
            .unit = Number{1, scale},
        };
        Number const valueBefore = before->at(sfTotalValueOutstanding);

        TER ter = tesSUCCESS;
        if (late)
        {
            std::uint32_t const dueDate = before->at(sfNextPaymentDueDate);
            env.close(NetClock::time_point{NetClock::duration{dueDate}} + std::chrono::seconds{1});
            // Late interest and the late fee are not tracked in the value; send
            // enough to cover them. The excess is not taken.
            Number const amount = result.roundedPayment * 3 + before->at(sfLoanServiceFee);
            env(loan::pay(
                    c.borrower,
                    c.loanKeylet.key,
                    STAmount{c.broker.asset, amount},
                    tfLoanLatePayment),
                Ter(std::ignore));
            ter = env.ter();
            env.close();
        }
        else
        {
            ter = payInstalment(env, c);
        }

        auto const after = env.le(c.loanKeylet);
        if (!BEAST_EXPECT(after))
            return {ter, result};
        result.drop = valueBefore - Number{after->at(sfTotalValueOutstanding)};
        return {ter, result};
    }

    // Late payments split the value the same way on-time payments do, so the
    // schedule guarantees hold when some payments are made late: every
    // payment lowers the value by the floor or the ceiling of PeriodicPayment,
    // never by zero, and the loan takes exactly PaymentTotal payments.
    void
    testLatePaymentsKeepSchedule()
    {
        for (auto const& version : versionCases())
        {
            for (auto row : scheduleRows())
            {
                row.lateInterestRate = TenthBips32{50'000};
                testcase << "Late payments keep the schedule: " << version.name << " " << row.name;
                withLoan(version.features, true, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                    for (std::uint32_t n = 1; n <= row.paymentTotal; ++n)
                    {
                        bool const late = n % 2 == 1;
                        auto const [ter, d] = payAndMeasure(env, c, late);
                        std::string const where = "payment " + std::to_string(n) +
                            (late ? " (late)" : "") + ": drop " + to_string(d.drop);
                        BEAST_EXPECTS(ter == tesSUCCESS, where + ", " + transToken(ter));
                        BEAST_EXPECTS(d.drop >= d.unit, where);
                        BEAST_EXPECTS(
                            d.drop == d.floorPayment || d.drop == d.roundedPayment, where);
                    }
                    expectPaidOff(env, c.loanKeylet);
                });
            }
        }
    }

    // Loans whose last payment needed a unit above the rounded PeriodicPayment. Only a
    // FixedPrecision vault (fixLendingProtocolV1_2 or LendingProtocolV1_3) gives them this
    // LoanScale.
    void
    testLastPaymentExtraUnit()
    {
        auto const rows = scheduleRows();
        FeatureBitset const fixedPrecision =
            all_ | featureLendingProtocolV1_1 | featureLendingProtocolV1_3;
        for (auto const& name : {"A: scale 8, last payment needs a unit", "B: default scale"})
        {
            auto const it = std::ranges::find_if(
                rows, [&](LoanRow const& r) { return std::string_view{r.name} == name; });
            if (!BEAST_EXPECT(it != rows.end()))
                continue;
            LoanRow const& row = *it;
            testcase << "Last payment needs an extra unit: " << row.name;
            withLoan(fixedPrecision, true, row, 0, [&](jtx::Env& env, LoanContext const& c) {
                for (std::uint32_t n = 1; n < row.paymentTotal; ++n)
                    BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);

                auto const loan = env.le(c.loanKeylet);
                if (!BEAST_EXPECT(loan))
                    return;
                BEAST_EXPECT(loan->at(sfPaymentRemaining) == 1);
                Number const rounded = roundPeriodicPayment(
                    c.broker.asset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale));
                BEAST_EXPECT(loan->at(sfTotalValueOutstanding) == rounded);
                BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                expectPaidOff(env, c.loanKeylet);
            });
        }
    }

    // ---- fixLendingProtocolV1_2 amortization factor: loans that predate it ----

    struct LoanSnapshot
    {
        Number value{};
        Number principal{};
        Number managementFee{};
        std::uint32_t remaining = 0;

        [[nodiscard]] Number
        interest() const
        {
            return value - principal - managementFee;
        }
    };

    static LoanSnapshot
    snapshotOf(jtx::Env const& env, Keylet const& loanKeylet)
    {
        auto const loan = env.le(loanKeylet);
        if (!loan)
            return LoanSnapshot{};
        return {
            .value = loan->at(sfTotalValueOutstanding),
            .principal = loan->at(sfPrincipalOutstanding),
            .managementFee = loan->at(sfManagementFeeOutstanding),
            .remaining = loan->at(sfPaymentRemaining),
        };
    }

    // A payment never raises a part of the loan and never makes the interest
    // outstanding negative: every part of the payment is non-negative.
    void
    expectNonNegativeParts(
        LoanSnapshot const& before,
        LoanSnapshot const& after,
        std::string const& where)
    {
        BEAST_EXPECTS(after.principal >= beast::kZero, where + ": principal");
        BEAST_EXPECTS(after.principal <= before.principal, where + ": principal part negative");
        BEAST_EXPECTS(after.managementFee >= beast::kZero, where + ": fee");
        BEAST_EXPECTS(
            after.managementFee <= before.managementFee, where + ": management fee part negative");
        BEAST_EXPECTS(after.interest() >= beast::kZero, where + ": interest outstanding negative");
        BEAST_EXPECTS(after.interest() <= before.interest(), where + ": interest part negative");
        BEAST_EXPECTS(after.value <= before.value, where + ": value part negative");
    }

    // Pays one transaction of amount and checks it succeeds and its parts are
    // non-negative.
    TER
    payAndCheck(
        jtx::Env& env,
        LoanContext const& c,
        Number const& amount,
        std::uint32_t flags,
        std::string const& where)
    {
        using namespace jtx;

        auto const before = snapshotOf(env, c.loanKeylet);
        // The fee grows with the number of installments the amount can cover.
        env(loan::pay(c.borrower, c.loanKeylet.key, STAmount{c.broker.asset, amount}, flags),
            Fee(env.current()->fees().base * 25),
            Ter(std::ignore));
        TER const ter = env.ter();
        env.close();
        BEAST_EXPECTS(ter == tesSUCCESS, where + ": " + transToken(ter));
        if (ter == tesSUCCESS)
            expectNonNegativeParts(before, snapshotOf(env, c.loanKeylet), where);
        return ter;
    }

    // The rounded PeriodicPayment plus the service fee, count times.
    static Number
    installments(jtx::Env const& env, LoanContext const& c, std::uint32_t count)
    {
        auto const loan = env.le(c.loanKeylet);
        return (roundPeriodicPayment(
                    c.broker.asset.raw(), loan->at(sfPeriodicPayment), loan->at(sfLoanScale)) +
                loan->at(sfLoanServiceFee)) *
            count;
    }

    // Pays regular installments, up to 100 a transaction, until the loan is paid
    // off.
    void
    payToTheEnd(jtx::Env& env, LoanContext const& c, std::string const& where)
    {
        for (int tx = 0; tx < 1'000; ++tx)
        {
            auto const before = snapshotOf(env, c.loanKeylet);
            if (before.remaining == 0)
                return;
            std::uint32_t const count = std::min<std::uint32_t>(before.remaining, 100);
            if (payAndCheck(
                    env,
                    c,
                    installments(env, c, count),
                    0,
                    where + " tx " + std::to_string(tx) + " remaining " +
                        std::to_string(before.remaining)) != tesSUCCESS)
                return;
            // Every payment takes at least one instalment.
            if (!BEAST_EXPECTS(
                    snapshotOf(env, c.loanKeylet).remaining < before.remaining,
                    where + ": no instalment paid"))
                return;
        }
        fail(where + ": loan not paid off");
    }

    enum class UpgradePayment { Regular, Late, Overpayment, FullPayment };

    static char const*
    toString(UpgradePayment p)
    {
        switch (p)
        {
            case UpgradePayment::Regular:
                return "regular";
            case UpgradePayment::Late:
                return "late";
            case UpgradePayment::Overpayment:
                return "overpayment";
            case UpgradePayment::FullPayment:
                return "full payment";
        }
        return "";
    }

    // A loan is created and two installments are paid without
    // fixLendingProtocolV1_2, on a vault without it. The amendment is enabled and the
    // loan is paid to the end with the given kind of payment. Rates and terms
    // are chosen so that the old amortization factor is measurably off: the
    // stored PeriodicPayment differs from the one the exact factor gives.
    void
    testFactorUpgrade()
    {
        std::vector<LoanRow> const rows{
            {
                // The yield theft loan.
                .name = "1,000,000 at 0.001%, daily, 3650 payments",
                .principal = Number{1'000'000},
                .interestRate = TenthBips32{1},
                .paymentTotal = 3'650,
                .paymentInterval = 86'400,
                .managementFeeRate = TenthBips16{1'000},
                .lateInterestRate = TenthBips32{50'000},
            },
            {
                // 16 digits, an instalment every minute.
                .name = "16 digits, 30 payments a minute apart",
                .principal = Number{519'846'137'986LL, -2},
                .interestRate = TenthBips32{60},
                .paymentTotal = 30,
                .paymentInterval = 60,
                .vaultScale = 2,
                .managementFeeRate = TenthBips16{1'000},
                .lateInterestRate = TenthBips32{50'000},
                .vaultDeposit = Number{20'000'000'000LL},
                .borrowerFunds = Number{20'000'000'000LL},
            },
        };
        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2] ||
                version.features[featureLendingProtocolV1_3])
                continue;
            VaultVersion const expectedVersion = std::string_view{version.name} == "Legacy"
                ? VaultVersion::Legacy
                : VaultVersion::CashBasis;
            for (auto const& row : rows)
            {
                for (auto const payment : {
                         UpgradePayment::Regular,
                         UpgradePayment::Late,
                         UpgradePayment::Overpayment,
                         UpgradePayment::FullPayment,
                     })
                {
                    testcase << "Loan created before fixLendingProtocolV1_2, exact factor after: "
                             << version.name << ", " << row.name << ", " << toString(payment);
                    withLoan(
                        version.features,
                        false,
                        row,
                        payment == UpgradePayment::Overpayment ? tfLoanOverpayment : 0,
                        [&](jtx::Env& env, LoanContext const& c) {
                            runFactorUpgrade(env, c, row, payment, expectedVersion);
                        });
                }
            }
        }
    }

    void
    runFactorUpgrade(
        jtx::Env& env,
        LoanContext const& c,
        LoanRow const& row,
        UpgradePayment payment,
        VaultVersion expectedVersion)
    {
        using namespace jtx;
        using namespace std::chrono_literals;

        auto const vault = env.le(c.broker.vaultKeylet());
        if (!BEAST_EXPECT(vault))
            return;
        BEAST_EXPECT(getVaultVersion(vault) == expectedVersion);
        BEAST_EXPECT(!env.current()->rules().enabled(fixLendingProtocolV1_2));

        std::string const where = toString(payment);
        std::int32_t const scale = env.le(c.loanKeylet)->at(sfLoanScale);
        Number const rate = loanPeriodicRate(row.interestRate, row.paymentInterval);
        Number const principal = env.le(c.loanKeylet)->at(sfPrincipalOutstanding);
        Number const storedPayment = env.le(c.loanKeylet)->at(sfPeriodicPayment);
        auto const oldPayment = xrpl::detail::loanPeriodicPayment(
            env.current()->rules(), principal, rate, row.paymentTotal);
        BEAST_EXPECT(storedPayment == oldPayment);

        // Two installments under the old factor.
        payAndCheck(env, c, installments(env, c, 2), 0, where + ": before the amendment");
        BEAST_EXPECT(snapshotOf(env, c.loanKeylet).remaining == row.paymentTotal - 2);

        env.enableFeature(fixLendingProtocolV1_2);
        env.close();
        BEAST_EXPECT(env.current()->rules().enabled(fixLendingProtocolV1_2));
        BEAST_EXPECT(getVaultVersion(env.le(c.broker.vaultKeylet())) == expectedVersion);

        // The exact factor gives another PeriodicPayment: this is a loan
        // the old factor got wrong.
        auto const exactPayment = xrpl::detail::loanPeriodicPayment(
            env.current()->rules(), principal, rate, row.paymentTotal);
        log << "old PeriodicPayment " << storedPayment << ", exact " << exactPayment << " ("
            << scale << ")" << std::endl;
        BEAST_EXPECT(exactPayment != storedPayment);

        auto const asset = c.broker.asset.raw();
        switch (payment)
        {
            case UpgradePayment::Regular:
                payAndCheck(env, c, installments(env, c, 1), 0, where + ": first after");
                break;
            case UpgradePayment::Late: {
                auto const loan = env.le(c.loanKeylet);
                std::uint32_t const dueDate = loan->at(sfNextPaymentDueDate);
                env.close(NetClock::time_point{NetClock::duration{dueDate}} + 1s);
                // Late interest and fee are not tracked; the excess is not taken.
                payAndCheck(
                    env, c, installments(env, c, 3), tfLoanLatePayment, where + ": late payment");
                break;
            }
            case UpgradePayment::Overpayment: {
                Number const extra =
                    roundToAsset(asset, principal / 100, scale, Number::RoundingMode::Downward);
                for (int i = 0; i < 2; ++i)
                {
                    auto const before = snapshotOf(env, c.loanKeylet);
                    payAndCheck(
                        env,
                        c,
                        installments(env, c, 1) + extra,
                        tfLoanOverpayment,
                        where + ": overpayment " + std::to_string(i));
                    auto const after = snapshotOf(env, c.loanKeylet);
                    // The overpayment is applied: it takes the instalment and
                    // the extra off the principal, less the interest part of
                    // the instalment.
                    BEAST_EXPECTS(
                        before.principal - after.principal >= extra,
                        where + ": overpayment not applied, principal " +
                            to_string(before.principal) + " to " + to_string(after.principal));
                }
                break;
            }
            case UpgradePayment::FullPayment: {
                auto const before = snapshotOf(env, c.loanKeylet);
                payAndCheck(
                    env,
                    c,
                    before.value * 2 + before.principal / 10,
                    tfLoanFullPayment,
                    where + ": full payment");
                break;
            }
        }
        payToTheEnd(env, c, where);
        expectPaidOff(env, c.loanKeylet);

        // Nothing is left outstanding anywhere.
        auto const vaultAfter = env.le(c.broker.vaultKeylet());
        auto const brokerAfter = env.le(keylet::loanBroker(c.broker.brokerID));
        if (BEAST_EXPECT(vaultAfter && brokerAfter))
        {
            BEAST_EXPECTS(
                vaultAfter->at(sfAssetsTotal) == vaultAfter->at(sfAssetsAvailable),
                where + ": vault assets total " + to_string(vaultAfter->at(sfAssetsTotal)) +
                    " available " + to_string(vaultAfter->at(sfAssetsAvailable)));
            BEAST_EXPECT(vaultAfter->at(sfLossUnrealized) == beast::kZero);
            BEAST_EXPECT(brokerAfter->at(sfDebtTotal) == beast::kZero);
        }
    }

    // Pinned, accepted behaviour: a pre-fixLendingProtocolV1_2 loan keeps its slightly low
    // PeriodicPayment. After the fix, overpayments re-amortize from that base: ~6% overpaid sheds
    // nearly all interest, later overpayments are ignored, and the loan still pays off. The loss is
    // bounded by the remaining interest.
    void
    testFactorUpgradeUnderchargedOverpayment()
    {
        using namespace jtx;

        LoanRow const row{
            .name = "5e15 at 0.001%, 68 s, 2000 payments",
            .assetType = AssetType::MPT,
            .principal = Number{5, 15},
            .interestRate = TenthBips32{1},
            .paymentTotal = 2'000,
            .paymentInterval = 68,
            .managementFeeRate = TenthBips16{10'000},
            .mptAssetScale = 1,
        };
        auto const cashBasis = withoutFixedPrecision(all_ | featureLendingProtocolV1_1);
        testcase << "Loan created before fixLendingProtocolV1_2, under-charged, overpaid after";
        withLoan(cashBasis, false, row, tfLoanOverpayment, [&](Env& env, LoanContext const& c) {
            BEAST_EXPECT(
                getVaultVersion(env.le(c.broker.vaultKeylet())) == VaultVersion::CashBasis);
            auto const periodicPayment = [&] {
                auto const loan = env.le(c.loanKeylet);
                if (!BEAST_EXPECT(loan))
                    return Number{};
                return Number{loan->at(sfPeriodicPayment)};
            };
            auto const expectState = [&](LoanSnapshot const& s,
                                         Number const& value,
                                         Number const& principal,
                                         Number const& fee,
                                         std::string const& where) {
                BEAST_EXPECTS(s.value == value, where + ": value " + to_string(s.value));
                BEAST_EXPECTS(
                    s.principal == principal, where + ": principal " + to_string(s.principal));
                BEAST_EXPECTS(
                    s.managementFee == fee, where + ": fee " + to_string(s.managementFee));
            };

            expectState(
                snapshotOf(env, c.loanKeylet),
                Number{5'000'000'006'575'359},
                Number{5, 15},
                Number{657'535},
                "created");
            BEAST_EXPECT(snapshotOf(env, c.loanKeylet).interest() == Number{5'917'824});
            Number const createdPayment{2'500'000'003'287'679'468LL, -6};
            BEAST_EXPECT(periodicPayment() == createdPayment);

            env.enableFeature(fixLendingProtocolV1_2);
            env.close();

            // The first regular payment re-syncs the loan: it is all principal.
            payAndCheck(env, c, installments(env, c, 1), 0, "regular");
            expectState(
                snapshotOf(env, c.loanKeylet),
                Number{4'997'500'006'572'072},
                Number{4'997'499'999'996'713},
                Number{657'535},
                "regular");

            // One overpayment of 2e12 (0.04% of the principal) cuts the net
            // interest by 38,792 of 5,917,824, about 0.66%.
            Number const extra{2, 12};
            payAndCheck(env, c, installments(env, c, 1) + extra, tfLoanOverpayment, "first");
            expectState(
                snapshotOf(env, c.loanKeylet),
                Number{4'993'000'006'525'681},
                Number{4'992'999'999'993'425},
                Number{653'224},
                "first overpayment");
            BEAST_EXPECT(snapshotOf(env, c.loanKeylet).interest() == Number{5'879'032});

            // Keep overpaying until an overpayment is ignored. An applied
            // overpayment always lowers the PeriodicPayment.
            int applied = 1;
            for (; applied < 200; ++applied)
            {
                Number const before = periodicPayment();
                payAndCheck(
                    env,
                    c,
                    installments(env, c, 1) + extra,
                    tfLoanOverpayment,
                    "overpayment " + std::to_string(applied));
                if (periodicPayment() == before)
                    break;
            }
            // 158 overpayments of 2e12, 6.32% of the principal in all, left
            // 29,327 of the 5,917,824 net interest. The 159th is ignored.
            BEAST_EXPECT(applied == 158);
            auto const settled = snapshotOf(env, c.loanKeylet);
            BEAST_EXPECT(settled.interest() == Number{29'327});
            BEAST_EXPECT(settled.managementFee == Number{3'162});
            Number const settledPayment{2'335'280'752'950'458'241LL, -6};
            BEAST_EXPECT(periodicPayment() == settledPayment);

            // Every further overpayment is ignored: the transaction succeeds,
            // takes only the instalment due plus the service fee of 1, and
            // leaves the schedule as it was.
            STAmount const balanceBefore = env.balance(c.borrower, c.broker.asset.raw()).value();
            payAndCheck(env, c, installments(env, c, 1) + extra, tfLoanOverpayment, "ignored");
            auto const after = snapshotOf(env, c.loanKeylet);
            BEAST_EXPECT(settled.value - after.value == Number{2'335'280'752'951});
            BEAST_EXPECT(after.interest() == Number{29'327});
            BEAST_EXPECT(after.managementFee == Number{3'162});
            BEAST_EXPECT(after.remaining == settled.remaining - 1);
            BEAST_EXPECT(periodicPayment() == settledPayment);
            STAmount const paid{c.broker.asset, Number{2'335'280'752'952}};
            BEAST_EXPECT(
                balanceBefore - env.balance(c.borrower, c.broker.asset.raw()).value() == paid);

            // The loan is not stuck.
            payToTheEnd(env, c, "after the ignored overpayment");
            expectPaidOff(env, c.loanKeylet);
            auto const vault = env.le(c.broker.vaultKeylet());
            if (BEAST_EXPECT(vault))
                BEAST_EXPECT(vault->at(sfAssetsTotal) == vault->at(sfAssetsAvailable));
        });
    }

    // 1'000 at 10%, six 30-day payments, 7.416% management fee. After two
    // payments the loan holds TVO 686, principal 673, fee 2 (the fee left after
    // an instalment rounds up).
    // Overpaying 1 to 47 units leaves the gross interest at 13. Recomputing the
    // fee from it would round it down to 0 and raise the net interest by one
    // unit; the fee instead falls only by its share of the drop in gross
    // interest, so it stays at 2 and the overpayment applies. The IOU row runs the same
    // loan at loan scale -2: the vault's AssetsTotal sets it on Legacy and
    // CashBasis, and sfScale sets it on FixedPrecision.
    void
    testSmallOverpaymentFeeRounding()
    {
        struct Case
        {
            LoanRow row;
            Number unit;
            std::int32_t loanScale;
        };
        std::vector<Case> const cases{
            {
                .row =
                    {
                        .name = "MPT",
                        .assetType = AssetType::MPT,
                        .principal = Number{1'000},
                        .interestRate = TenthBips32{10'000},
                        .paymentTotal = 6,
                        .managementFeeRate = TenthBips16{7'416},
                        .mptAssetScale = 1,
                    },
                .unit = Number{1},
                .loanScale = 0,
            },
            {
                .row =
                    {
                        .name = "IOU scale -2",
                        .principal = Number{10},
                        .interestRate = TenthBips32{10'000},
                        .paymentTotal = 6,
                        .vaultScale = 2,
                        .managementFeeRate = TenthBips16{7'416},
                        .vaultDeposit = Number{2, 13},
                    },
                .unit = Number{1, -2},
                .loanScale = -2,
            },
        };

        for (auto const& version : versionCases())
        {
            for (auto const& [row, unit, loanScale] : cases)
            {
                for (std::int64_t const extra : {1, 2, 47})
                {
                    testcase << "Small overpayment, fee rounding: " << version.name << " "
                             << row.name << " x=" << extra;
                    withLoan(
                        version.features,
                        true,
                        row,
                        tfLoanOverpayment,
                        [&](jtx::Env& env, LoanContext const& c) {
                            BEAST_EXPECT(payInstalment(env, c) == tesSUCCESS);
                            auto const loanBefore = env.le(c.loanKeylet);
                            auto const vaultBefore = env.le(c.broker.vaultKeylet());
                            if (!BEAST_EXPECT(loanBefore && vaultBefore))
                                return;
                            BEAST_EXPECT(loanBefore->at(sfLoanScale) == loanScale);

                            TER const ter = payInstalment(env, c, unit * extra, tfLoanOverpayment);
                            BEAST_EXPECTS(ter == tesSUCCESS, transToken(ter));
                            auto const loanAfter = env.le(c.loanKeylet);
                            auto const vaultAfter = env.le(c.broker.vaultKeylet());
                            if (!BEAST_EXPECT(loanAfter && vaultAfter))
                                return;

                            // The overpayment is applied as principal only.
                            BEAST_EXPECTS(
                                loanAfter->at(sfPeriodicPayment) <
                                    loanBefore->at(sfPeriodicPayment),
                                "overpayment of " + std::to_string(extra) + " ignored");
                            BEAST_EXPECT(loanAfter->at(sfPaymentRemaining) == 4);
                            BEAST_EXPECT(
                                loanAfter->at(sfTotalValueOutstanding) == unit * (686 - extra));
                            BEAST_EXPECT(
                                loanAfter->at(sfPrincipalOutstanding) == unit * (673 - extra));
                            BEAST_EXPECT(loanAfter->at(sfManagementFeeOutstanding) == unit * 2);

                            // The re-amortization does not change the vault's
                            // interest: the vault receives the principal paid
                            // plus exactly the interest the loan no longer owes.
                            auto const netInterest = [](auto const& loan) {
                                return Number{loan->at(sfTotalValueOutstanding)} -
                                    loan->at(sfPrincipalOutstanding) -
                                    loan->at(sfManagementFeeOutstanding);
                            };
                            Number const principalPaid =
                                Number{loanBefore->at(sfPrincipalOutstanding)} -
                                loanAfter->at(sfPrincipalOutstanding);
                            Number const interestPaid =
                                netInterest(loanBefore) - netInterest(loanAfter);
                            Number const cashDelta = Number{vaultAfter->at(sfAssetsAvailable)} -
                                vaultBefore->at(sfAssetsAvailable);
                            Number const totalDelta = Number{vaultAfter->at(sfAssetsTotal)} -
                                vaultBefore->at(sfAssetsTotal);
                            BEAST_EXPECT(cashDelta == principalPaid + interestPaid);
                            switch (getVaultVersion(vaultAfter))
                            {
                                case VaultVersion::Legacy:
                                    // Interest was booked at LoanSet.
                                    BEAST_EXPECT(totalDelta == beast::kZero);
                                    break;
                                case VaultVersion::CashBasis:
                                    BEAST_EXPECT(totalDelta == interestPaid);
                                    break;
                                case VaultVersion::FixedPrecision:
                                    BEAST_EXPECT(totalDelta == interestPaid);
                                    BEAST_EXPECT(
                                        Number{vaultAfter->at(sfAssetsDeployed)} -
                                            vaultBefore->at(sfAssetsDeployed) ==
                                        -principalPaid);
                                    BEAST_EXPECT(
                                        Number{vaultAfter->at(sfYieldUnrealized)} -
                                            vaultBefore->at(sfYieldUnrealized) ==
                                        -interestPaid);
                                    break;
                            }

                            while (true)
                            {
                                auto const loan = env.le(c.loanKeylet);
                                if (!BEAST_EXPECT(loan) || loan->at(sfPaymentRemaining) == 0)
                                    break;
                                TER const t = payInstalment(env, c);
                                if (!BEAST_EXPECTS(t == tesSUCCESS, transToken(t)))
                                    break;
                            }
                            expectPaidOff(env, c.loanKeylet);
                        });
                }
            }
        }
    }

    // A loan whose management fee needs a 19-digit product, so that rounding
    // the product to nearest rounds it up before the fee is rounded down. The
    // rate is 100% a year, the vault scale is 6 and the broker fee is 9.999%.
    struct FeeRow
    {
        char const* name;
        Number principal;
        std::uint32_t paymentTotal;
        // The management fee stored by LoanSet without and with fixLendingProtocolV1_2.
        Number feeBefore;
        Number feeAfter;
    };

    static std::vector<FeeRow>
    managementFeeRows()
    {
        return {
            {
                .name = "one payment",
                .principal = Number{61'500'000'000'667LL, -5},
                .paymentTotal = 1,
                .feeBefore = Number{922'407'750'010'004LL, -6},
                .feeAfter = Number{922'407'750'010'003LL, -6},
            },
            {
                .name = "three payments",
                .principal = Number{61'500'000'012'124LL, -5},
                .paymentTotal = 3,
                .feeBefore = Number{865'204'168'775'216LL, -6},
                .feeAfter = Number{865'204'168'775'215LL, -6},
            },
            {
                // The fee stored at creation is the same with and without the
                // fix; the loan is paid off either way.
                .name = "two payments",
                .principal = Number{61'500'000'043'294LL, -5},
                .paymentTotal = 2,
                .feeBefore = Number{873'859'974'299'379LL, -6},
                .feeAfter = Number{873'859'974'299'379LL, -6},
            },
        };
    }

    static LoanRow
    managementFeeLoanRow(FeeRow const& row)
    {
        return {
            .name = row.name,
            .principal = row.principal,
            .interestRate = TenthBips32{100'000},
            .paymentTotal = row.paymentTotal,
            .paymentInterval = 15 * 365 * 24 * 60 * 60 / row.paymentTotal,
            .vaultScale = 6,
            .managementFeeRate = TenthBips16{9'999},
            .vaultDeposit = Number{620'000'000},
            .borrowerFunds = Number{12'000'000'000LL},
            .redemptionOffset = 900'000'000,
        };
    }

    // LoanSet rounds the management fee down exactly with fixLendingProtocolV1_2.
    // Without it the fee can be one unit high.
    void
    testManagementFeeRoundsDown()
    {
        for (auto const& version : versionCases())
        {
            for (bool const fix : {false, true})
            {
                if (!fix && version.features[fixLendingProtocolV1_2])
                    continue;
                for (auto const& row : managementFeeRows())
                {
                    testcase << "Management fee of " << row.name << ": " << version.name
                             << (fix ? " with" : " without") << " fixLendingProtocolV1_2";
                    withLoan(
                        version.features,
                        fix,
                        managementFeeLoanRow(row),
                        0,
                        [&](jtx::Env& env, LoanContext const& c) {
                            auto const loan = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(loan))
                                return;
                            Number const expected = fix ? row.feeAfter : row.feeBefore;
                            Number const fee = loan->at(sfManagementFeeOutstanding);
                            BEAST_EXPECTS(
                                fee == expected,
                                "expected " + to_string(expected) + ", got " + to_string(fee));
                        });
                }
            }
        }
    }

    // A loan created without fixLendingProtocolV1_2 can store a management fee one
    // unit above the exact one. After the amendment the fee recomputed on an
    // overpayment is rounded down exactly. The loan must still pay off to zero,
    // with and without an overpayment.
    void
    testUpgradeManagementFee()
    {
        for (auto const& version : versionCases())
        {
            if (version.features[fixLendingProtocolV1_2])
                continue;
            for (auto const& row : managementFeeRows())
            {
                for (bool const overpay : {false, true})
                {
                    if (overpay && row.paymentTotal == 1)
                        continue;
                    testcase << "Management fee of loan created before fixLendingProtocolV1_2: "
                             << row.name << ", " << version.name
                             << (overpay ? ", with an overpayment" : "");
                    withLoan(
                        version.features,
                        false,
                        managementFeeLoanRow(row),
                        tfLoanOverpayment,
                        [&](jtx::Env& env, LoanContext const& c) {
                            auto const loan = env.le(c.loanKeylet);
                            if (!BEAST_EXPECT(loan))
                                return;
                            BEAST_EXPECT(loan->at(sfManagementFeeOutstanding) == row.feeBefore);

                            env.enableFeature(fixLendingProtocolV1_2);
                            env.close();

                            for (std::uint32_t n = 0; n < row.paymentTotal; ++n)
                            {
                                auto const remaining = env.le(c.loanKeylet)->at(sfPaymentRemaining);
                                if (remaining == 0)
                                    break;
                                TER const ter = (overpay && n == 0)
                                    ? payInstalment(env, c, Number{10'000'000}, tfLoanOverpayment)
                                    : payInstalment(env, c);
                                BEAST_EXPECT(ter == tesSUCCESS);
                            }
                            expectPaidOff(env, c.loanKeylet);
                        });
                }
            }
        }
    }

    // Full payment interest ten seconds after loan creation (principal 1000000000249111,
    // scale 0, 12 payments left). The exact value is P x (1% + 12% x 10 / 365 days) =
    // 10000038054241.49999661, half a unit from either neighbour: rounding it down, as without
    // the fix, gives 10000038054241, and rounding it up gives 10000038054242. The management fee
    // rate is zero, so the charge is the interest. A full payment one unit short of the
    // principal, the close payment fee and interest returns tecINSUFFICIENT_PAYMENT; the exact
    // amount pays the loan off and charges interest.
    //
    // A loan created with fixLendingProtocolV1_2 starts one ledger interval earlier, so the same
    // payment comes twenty seconds after creation. For that age the principal 1000000002482955
    // gives P x (1% + 12% x 20 / 365 days) = 10000076128330.49999658, again half a unit from
    // either neighbour.
    void
    expectFullPaymentInterest(
        FeatureBitset features,
        bool enableFix,
        Number const& principal,
        std::uint32_t age,
        Number const& interest)
    {
        using namespace jtx;

        LoanRow const row{
            .name = "full payment interest",
            .principal = principal,
            .interestRate = TenthBips32{12'000},
            .paymentTotal = 12,
            .vaultScale = 0,
            .closeInterest = TenthBips32{1'000},
        };
        withLoan(features, enableFix, row, 0, [&](Env& env, LoanContext const& c) {
            auto const loan = env.le(c.loanKeylet);
            if (!BEAST_EXPECT(loan))
                return;
            BEAST_EXPECT(
                env.current()->parentCloseTime().time_since_epoch().count() -
                    loan->at(sfStartDate) ==
                age);

            Number const due =
                loan->at(sfPrincipalOutstanding) + loan->at(sfClosePaymentFee) + interest;
            auto const before = env.balance(c.borrower, c.broker.asset);
            env(loan::pay(c.borrower, c.loanKeylet.key, c.broker.asset(due - 1), tfLoanFullPayment),
                Ter(tecINSUFFICIENT_PAYMENT));
            env(loan::pay(c.borrower, c.loanKeylet.key, c.broker.asset(due), tfLoanFullPayment),
                Ter(tesSUCCESS));
            env.close();
            auto const after = env.balance(c.borrower, c.broker.asset);
            BEAST_EXPECTS(
                Number{before - after} == due,
                "charged " + to_string(Number{before - after} - due + interest));
            expectPaidOff(env, c.loanKeylet);
        });
    }

    // The full payment interest is rounded up at every step with fixLendingProtocolV1_2, on
    // every vault version, and down without it.
    void
    testFullPaymentInterest()
    {
        // Without the fix the loan is ten seconds old at the payment and the interest is
        // rounded down.
        Number const principal{1'000'000'000'249'111LL, 0};
        Number const roundedDown{10'000'038'054'241LL, 0};
        // With the fix, which withLoan enables before the loan is created, the loan is twenty
        // seconds old and the interest is rounded up.
        Number const principalAtTwenty{1'000'000'002'482'955LL, 0};
        Number const roundedUpAtTwenty{10'000'076'128'331LL, 0};
        for (auto const& version : versionCases())
        {
            testcase << "Full payment interest rounding: " << version.name;
            expectFullPaymentInterest(
                version.features, true, principalAtTwenty, 20, roundedUpAtTwenty);
            if (version.features[fixLendingProtocolV1_2])
                continue;
            expectFullPaymentInterest(version.features, false, principal, 10, roundedDown);
        }
    }

    void
    runAmendmentIndependent()
    {
        for (auto const flags : {0u, tfLoanOverpayment})
            testYieldTheftRounding(flags);
        testBugOverpaymentPrincipalChange();
        testBugOverpayUnroundedAmount();
        testBugVaultWithdrawFixedSharesRoundsToZero(
            all_ - fixCleanup3_4_0 - fixLendingProtocolV1_2);
        testBugVaultWithdrawFixedSharesRoundsToZero(all_ - fixCleanup3_4_0);
        testBugVaultWithdrawFixedSharesRoundsToZero(all_);
        testBugVaultWithdrawDustVsAssetsTotal(all_ - fixCleanup3_4_0);
        testBugVaultWithdrawDustVsAssetsTotal(all_);
        testBugInterestDueDeltaCrash();
        testBugOverpayTheoreticalInterest(all_ - fixCleanup3_2_0, 4);
        testBugOverpayTheoreticalInterest(all_, 60);
        // Without fixLendingProtocolV1_2 the off-grid interest also sets the new value.
        testBugOverpayTheoreticalInterest(all_ - fixCleanup3_2_0 - fixLendingProtocolV1_2, 4);
        testBugOverpayTheoreticalInterest(all_ - fixLendingProtocolV1_2, 60);
        // all_ excludes V1.1; amendmentCombinations never pairs it with the
        // sticking schedule. Run that combination explicitly.
        testIntegerScalePrincipalSticks(all_ | featureLendingProtocolV1_1);
        testScheduleGuarantees();
        testMptNearMaximum();
        testOverpaymentRealignsValue();
        testOverpaymentMinimum();
        testWithoutAmendment();
        testUpgrade();
        testFeeOnlyInstalment();
        testScheduledFeeOnEveryVersion();
        testLateInterestCatchUp();
        testLateInterestMinimum();
        testLateInterestExactUnit();
        testLateFinalInstalment();
        testNoPrincipalInstalmentPaidLate();
        testLatePaymentsKeepSchedule();
        testLastPaymentExtraUnit();
        testFactorUpgrade();
        testFactorUpgradeUnderchargedOverpayment();
        testSmallOverpaymentFeeRounding();
        testManagementFeeRoundsDown();
        testUpgradeManagementFee();
        testFullPaymentInterest();
    }

    // Tests run under each entry in amendmentCombinations().
    void
    runAmendmentSensitive(FeatureBitset features)
    {
        testDustManipulation(features);
        testRoundingAllowsUndercoverage(features);
        testIntegerScalePrincipalSticks(features);
#if LOAN_TODO
        testLoanCoverMinimumRoundingExploit(features);
#endif
    }

public:
    void
    run() override
    {
        runAmendmentIndependent();
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            runAmendmentSensitive(features);
    }
};

BEAST_DEFINE_TESTSUITE(LoanRounding, tx, xrpl);

}  // namespace xrpl::test
