#include <test/app/invariants/InvariantsBase.h>
#include <test/app/lending/LoanTestBase.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/Oracle.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/unit_test/SuiteJournal.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STArray.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/Units.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class LoanInvariants_test : public LoanTestBase
{
private:
    // Each of these regression tests reproduces a single fuzzer-found (FIND-*)
    // scenario against xrpl::detail::computePeriodicPayment /
    // loanComputePaymentParts. They're merged into one function, one block
    // per finding, because each is a narrow, self-contained repro that
    // shares little beyond the surrounding scaffold.
    void
    testLoanPayComputePeriodicPaymentInvariants(FeatureBitset features)
    {
        using namespace jtx;
        using namespace std::chrono_literals;
        using namespace lending;

        // From FIND-012
        {
            testcase << "LoanPay xrpl::detail::computePeriodicPayment : "
                        "valid rate";

            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            BrokerParameters const brokerParams;
            env.fund(XRP(brokerParams.vaultDeposit * 100), issuer, lender, borrower);
            env.close();

            PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
            BrokerInfo const broker{createVaultAndBroker(env, xrpAsset, lender, brokerParams)};

            using namespace loan;

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            Number const principalRequest{640562, -5};

            Number const serviceFee{2462611968};
            std::uint32_t const numPayments{4294967295 / 800};

            auto createJson = env.json(
                set(borrower, broker.brokerID, principalRequest),
                Fee(loanSetFee),
                kLoanServiceFee(serviceFee),
                kPaymentTotal(numPayments),
                Json(sfCounterpartySignature, json::ValueType::Object));

            createJson["CloseInterestRate"] = 55374;
            createJson["ClosePaymentFee"] = "3825205248";
            createJson["LatePaymentFee"] = "237";
            createJson["LoanOriginationFee"] = "0";
            createJson["OverpaymentFee"] = 35167;
            createJson["OverpaymentInterestRate"] = 1360;
            createJson["PaymentInterval"] = 727;

            auto const keylet = nextLoanKeylet(env, broker);

            createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
            // Fails in preclaim because principal requested can't be
            // represented as XRP
            env(createJson, Ter(tecPRECISION_LOSS));
            env.close();

            BEAST_EXPECT(!env.le(keylet));

            Number const actualPrincipal{6};

            createJson[sfPrincipalRequested] = actualPrincipal;
            createJson.removeMember(sfSequence.jsonName);
            createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
            // Fails in doApply because the payment is too small to be
            // represented as XRP.
            env(createJson, Ter(tecPRECISION_LOSS));
            env.close();
        }

        // From FIND-010
        {
            testcase << "xrpl::loanComputePaymentParts : valid total interest";

            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            PrettyAsset const iouAsset = createFundedIouAsset(env, issuer, lender, borrower);

            BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};

            using namespace loan;

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            Number const principalRequest{1, 3};

            auto createJson = env.json(
                set(borrower, broker.brokerID, principalRequest),
                Fee(loanSetFee),
                Json(sfCounterpartySignature, json::ValueType::Object));

            createJson["CloseInterestRate"] = 47299;
            createJson["ClosePaymentFee"] = "3985819770";
            createJson["InterestRate"] = 92;
            createJson["LatePaymentFee"] = "3866894865";
            createJson["LoanOriginationFee"] = "0";
            createJson["LoanServiceFee"] = "2348810240";
            createJson["OverpaymentFee"] = 58545;
            createJson["PaymentInterval"] = 60;
            createJson["PaymentTotal"] = 1;
            createJson["PrincipalRequested"] = "0.000763058";

            auto const keylet = nextLoanKeylet(env, broker);

            createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
            env(createJson);
            env.close();

            auto loanPayTx = env.json(pay(borrower, keylet.key, STAmount{broker.asset, Number{}}));
            loanPayTx["Amount"]["value"] = "0.000281284125490196";
            env(loanPayTx, Ter(tecINSUFFICIENT_PAYMENT));
            env.close();
        }

        // From FIND-009
        {
            testcase << "xrpl::loanComputePaymentParts : totalPrincipalPaid "
                        "rounded";

            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            PrettyAsset const iouAsset = createFundedIouAsset(env, issuer, lender, borrower);

            BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};

            using namespace loan;

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            Number const principalRequest{1, 3};

            auto createJson = env.json(
                set(borrower, broker.brokerID, principalRequest),
                Fee(loanSetFee),
                Json(sfCounterpartySignature, json::ValueType::Object));

            createJson["ClosePaymentFee"] = "0";
            createJson["InterestRate"] = 24346;
            createJson["LateInterestRate"] = 65535;
            createJson["LatePaymentFee"] = "0";
            createJson["LoanOriginationFee"] = "218";
            createJson["LoanServiceFee"] = "0";
            createJson["PaymentInterval"] = 60;
            createJson["PaymentTotal"] = 5678;
            createJson["PrincipalRequested"] = "9924.81";

            auto const keylet = nextLoanKeylet(env, broker);

            createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
            env(createJson, Ter(tesSUCCESS));
            env.close();

            auto const baseFee = env.current()->fees().base;

            auto const stateBefore = getCurrentState(env, broker, keylet);

            {
                auto loanPayTx =
                    env.json(pay(borrower, keylet.key, STAmount{broker.asset, Number{}}));
                Number const amount{3074'745'058'823'529, -12};
                BEAST_EXPECT(to_string(amount) == "3074.745058823529");
                XRPAmount const payFee{
                    baseFee *
                    (amount / stateBefore.periodicPayment / kLoanPaymentsPerFeeIncrement + 1)};
                loanPayTx["Amount"]["value"] = to_string(amount);
                env(loanPayTx, Fee(payFee), Ter(tesSUCCESS));
                env.close();
            }

            {
                auto loanPayTx =
                    env.json(pay(borrower, keylet.key, STAmount{broker.asset, Number{}}));
                Number const amount{6732'118'170'944'051, -12};
                BEAST_EXPECT(to_string(amount) == "6732.118170944051");
                XRPAmount const payFee{
                    baseFee *
                    (amount / stateBefore.periodicPayment / kLoanPaymentsPerFeeIncrement + 1)};
                loanPayTx["Amount"]["value"] = to_string(amount);
                env(loanPayTx, Fee(payFee), Ter(tesSUCCESS));
                env.close();
            }

            auto const stateAfter = getCurrentState(env, broker, keylet);
            // Total interest outstanding is non-negative
            BEAST_EXPECT(stateAfter.totalValue >= stateAfter.principalOutstanding);
            // Principal paid is non-negative
            BEAST_EXPECT(stateBefore.principalOutstanding >= stateAfter.principalOutstanding);
            // Total value change is non-negative
            BEAST_EXPECT(stateBefore.totalValue >= stateAfter.totalValue);
            // Value delta is larger or same as principal delta (meaning
            // non-negative interest paid)
            BEAST_EXPECT(
                (stateBefore.totalValue - stateAfter.totalValue) >=
                (stateBefore.principalOutstanding - stateAfter.principalOutstanding));
        }

        // From FIND-008
        {
            testcase << "xrpl::loanComputePaymentParts : loanValueChange rounded";

            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            PrettyAsset const iouAsset =
                createFundedIouAsset(env, issuer, lender, borrower, 100'000'000, 10'000'000);

            BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};
            {
                auto const coverDepositValue =
                    broker.asset(broker.params.coverDeposit * 10).value();
                env(loan_broker::coverDeposit(lender, broker.brokerID, coverDepositValue));
                env.close();
            }

            using namespace loan;

            auto const loanSetFee = Fee(env.current()->fees().base * 2);
            Number const principalRequest{1, 3};

            auto createJson = env.json(
                set(borrower, broker.brokerID, principalRequest),
                Fee(loanSetFee),
                Json(sfCounterpartySignature, json::ValueType::Object));

            createJson["ClosePaymentFee"] = "0";
            createJson["InterestRate"] = 12833;
            createJson["LateInterestRate"] = 77048;
            createJson["LatePaymentFee"] = "0";
            createJson["LoanOriginationFee"] = "218";
            createJson["LoanServiceFee"] = "0";
            createJson["PaymentInterval"] = 752;
            createJson["PaymentTotal"] = 5678;
            createJson["PrincipalRequested"] = "9924.81";

            auto const keylet = nextLoanKeylet(env, broker);

            createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
            env(createJson, Ter(tesSUCCESS));
            env.close();

            auto const baseFee = env.current()->fees().base;

            auto const stateBefore = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(stateBefore.paymentRemaining == 5678);
            BEAST_EXPECT(stateBefore.paymentRemaining > kLoanMaximumPaymentsPerTransaction);

            auto loanPayTx = env.json(pay(borrower, keylet.key, STAmount{broker.asset, Number{}}));
            Number const amount{9924'81, -2};
            BEAST_EXPECT(to_string(amount) == "9924.81");
            XRPAmount const payFee{
                baseFee *
                (amount / stateBefore.periodicPayment / kLoanPaymentsPerFeeIncrement + 1)};
            loanPayTx["Amount"]["value"] = to_string(amount);
            env(loanPayTx, Fee(payFee), Ter(tesSUCCESS));
            env.close();

            auto const stateAfter = getCurrentState(env, broker, keylet);
            BEAST_EXPECT(
                stateAfter.paymentRemaining ==
                stateBefore.paymentRemaining - kLoanMaximumPaymentsPerTransaction);
        }
    }

    void
    testLoanPayDebtDecreaseInvariant(FeatureBitset features)
    {
        // From FIND-007
        testcase << "LoanPay xrpl::LoanPay::doApply : debtDecrease "
                    "rounding good";

        using namespace jtx;
        using namespace std::chrono_literals;
        using namespace lending;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        PrettyAsset const iouAsset = createFundedIouAsset(env, issuer, lender, borrower);

        BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};

        using namespace loan;

        auto const baseFee = env.current()->fees().base;
        auto const loanSetFee = Fee(baseFee * 2);
        Number const principalRequest{1, 3};

        auto createJson = env.json(
            set(borrower, broker.brokerID, principalRequest),
            Fee(loanSetFee),
            Json(sfCounterpartySignature, json::ValueType::Object));

        createJson["ClosePaymentFee"] = "0";
        createJson["GracePeriod"] = 60;
        createJson["InterestRate"] = 24346;
        createJson["LateInterestRate"] = 65535;
        createJson["LatePaymentFee"] = "0";
        createJson["LoanOriginationFee"] = "218";
        createJson["LoanServiceFee"] = "0";
        createJson["PaymentInterval"] = 60;
        createJson["PaymentTotal"] = 5678;
        createJson["PrincipalRequested"] = "9924.81";

        auto const keylet = nextLoanKeylet(env, broker);

        createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
        env(createJson, Ter(tesSUCCESS));
        env.close();

        auto const pseudoAcct = brokerPseudoAccount(env, broker, lender);

        VerifyLoanStatus const verifyLoanStatus(env, broker, pseudoAcct, keylet);
        auto const originalState = getCurrentState(env, broker, keylet);
        verifyLoanStatus(originalState);

        Number const payment{3'269'349'176'470'588, -12};
        XRPAmount const payFee{
            baseFee *
            ((payment / originalState.periodicPayment) / kLoanPaymentsPerFeeIncrement + 1)};
        auto const loanPayTx =
            env.json(pay(borrower, keylet.key, STAmount{broker.asset, payment}), Fee(payFee));
        BEAST_EXPECT(to_string(payment) == "3269.349176470588");
        env(loanPayTx, Ter(tesSUCCESS));
        env.close();

        auto const newState = getCurrentState(env, broker, keylet);
        BEAST_EXPECT(
            isRounded(broker.asset, newState.managementFeeOutstanding, originalState.loanScale));
        BEAST_EXPECT(newState.managementFeeOutstanding < originalState.managementFeeOutstanding);
        BEAST_EXPECT(isRounded(broker.asset, newState.totalValue, originalState.loanScale));
        BEAST_EXPECT(
            isRounded(broker.asset, newState.principalOutstanding, originalState.loanScale));
    }

    // Verify an overpayment cannot reduce principal without covering and
    // advancing at least one scheduled instalment: reject an extra-only amount,
    // but accept an instalment plus extra. Enable V1_1 explicitly because
    // LoanTestBase::all_ excludes it.
    void
    testLoanPayOverpaymentScheduleInvariant(FeatureBitset features)
    {
        testcase("LoanPay overpayment schedule advancement");

        using namespace jtx;
        using namespace loan;

        Env env{*this, features | featureLendingProtocolV1_1};

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        PrettyAsset const asset{xrpIssue(), 1000};

        BrokerInfo const broker = createVaultAndBroker(
            env,
            asset,
            lender,
            {
                .vaultDeposit = asset(100'000).value(),
                .managementFeeRate = TenthBips16(10'000),
            });

        auto const loanSetFee = Fee(env.current()->fees().base * 2);

        // Principal 10,000 over 3 payments, overpayment enabled. One scheduled
        // payment is ~3,333, so an amount well below that cannot cover one.
        auto const loanKeylet = nextLoanKeylet(env, broker);
        env(loan::set(borrower, broker.brokerID, asset(10'000).value(), tfLoanOverpayment),
            Sig(sfCounterpartySignature, lender),
            loan::kPaymentInterval(86400 * 30),
            loan::kPaymentTotal(3),
            loan::kOverpaymentInterestRate(TenthBips32(percentageToTenthBips(20))),
            loanSetFee);
        env.close();

        auto const before = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(before.paymentRemaining == 3);

        STAmount const belowOnePayment = asset(1'000).value();
        BEAST_EXPECT((belowOnePayment < STAmount{asset, before.periodicPayment}));

        auto const payFee = Fee(env.current()->fees().base * 2);

        // The amount does not cover a scheduled payment, so makeRegularPayment makes zero scheduled
        // payments and returns tecINSUFFICIENT_PAYMENT before the Extra branch runs. Were the
        // payment to succeed while touching only principal, PaymentRemaining and NextPaymentDueDate
        // would silently fail to advance.
        env(pay(borrower, loanKeylet.key, belowOnePayment, tfLoanOverpayment),
            payFee,
            Ter(tecINSUFFICIENT_PAYMENT));
        env.close();

        auto const afterReject = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(afterReject.paymentRemaining == before.paymentRemaining);
        BEAST_EXPECT(afterReject.principalOutstanding == before.principalOutstanding);
        BEAST_EXPECT(afterReject.nextPaymentDate == before.nextPaymentDate);

        // PaymentRemaining drops by one, NextPaymentDueDate advances by one interval, and
        // PrincipalOutstanding strictly decreases (by more than a plain payment thanks to the
        // extra).
        STAmount const onePaymentPlusExtra = asset(5'000).value();
        env(pay(borrower, loanKeylet.key, onePaymentPlusExtra, tfLoanOverpayment), payFee);
        env.close();

        auto const afterPay = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(afterPay.paymentRemaining == before.paymentRemaining - 1);
        BEAST_EXPECT(afterPay.principalOutstanding < before.principalOutstanding);
        BEAST_EXPECT(afterPay.nextPaymentDate == before.nextPaymentDate + before.paymentInterval);
    }

    void
    testAccountSendMptMinAmountInvariant(FeatureBitset features)
    {
        // (From FIND-006)
        testcase << "LoanSet trigger xrpl::accountSendMPT : minimum amount "
                    "and MPT";

        using namespace jtx;
        using namespace std::chrono_literals;
        Env env(*this, features);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        env.fund(XRP(1'000'000), issuer, lender, borrower);
        env.close();

        MPTTester mptt{env, issuer, kMptInitNoFund};
        mptt.create({.flags = tfMPTCanClawback | tfMPTCanTransfer | tfMPTCanLock});
        PrettyAsset const mptAsset = mptt.issuanceID();
        mptt.authorize({.account = lender});
        mptt.authorize({.account = borrower});
        env(pay(issuer, lender, mptAsset(2'000'000)));
        env(pay(issuer, borrower, mptAsset(1'000)));
        env.close();

        BrokerInfo const broker{createVaultAndBroker(env, mptAsset, lender)};

        using namespace loan;

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        Number const principalRequest{1, 3};

        auto createJson = env.json(
            set(borrower, broker.brokerID, principalRequest),
            Fee(loanSetFee),
            Json(sfCounterpartySignature, json::ValueType::Object));

        createJson["CloseInterestRate"] = 76671;
        createJson["ClosePaymentFee"] = "2061925410";
        createJson["GracePeriod"] = 434;
        createJson["InterestRate"] = 50302;
        createJson["LateInterestRate"] = 30322;
        createJson["LatePaymentFee"] = "294427911";
        createJson["LoanOriginationFee"] = "3250635102";
        createJson["LoanServiceFee"] = "9557386";
        createJson["OverpaymentFee"] = 51249;
        createJson["OverpaymentInterestRate"] = 14304;
        createJson["PaymentInterval"] = 434;
        createJson["PaymentTotal"] = "2891743748";
        createJson["PrincipalRequested"] = "8516.98";

        createJson = env.json(createJson, Sig(sfCounterpartySignature, lender));
        env(createJson, Ter(temINVALID));
        env.close();
    }

    // Verify that LoanPay, LoanBrokerCoverWithdraw, and LoanSet all use the
    // same vault-scale minimum cover when fixCleanup3_2_0 is enabled.
    // Before the amendment, each transactor computed its minimum cover at a
    // different precision (loanScale, debtScale, or the raw unrounded
    // tenthBipsOfValue), which could lead to inconsistent decisions for the
    // same broker state.  After the amendment all three use
    // minimumBrokerCover at vaultScale.
    void
    testMinimumBrokerCoverConsistency(FeatureBitset features)
    {
        using namespace jtx;
        using namespace loan;
        using namespace loan_broker;

        bool const withAmendment = features[fixCleanup3_2_0];

        struct Ctx
        {
            jtx::Account issuer;
            jtx::Account lender;
            jtx::Account borrower;
            jtx::PrettyAsset iou;
            BrokerInfo broker;
            BrokerParameters brokerParams;
        };

        // Shared setup, parametrized by vaultDeposit (the only varying setup
        // field across the three scenarios).  Each call runs in its own Env
        // so multiple invocations within one scenario cannot interfere.
        // The caller is responsible for invoking testcase(...) before the
        // first runTest call of each scenario.
        auto const runTest = [&](Number vaultDeposit, auto&& body) {
            Env env(*this, features);

            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            env.fund(XRP(1'000'000'000), issuer, lender, borrower);
            env.close();

            // Enable clawback on the issuer *before* any trust lines exist
            // (asfAllowTrustLineClawback requires an empty owner directory).
            env(fset(issuer, asfAllowTrustLineClawback));
            env.close();

            PrettyAsset const iou = issuer[iouCurrency_];
            env(trust(lender, iou(1'000'000'000)));
            env(trust(borrower, iou(1'000'000'000)));
            env.close();
            env(pay(issuer, lender, iou(100'000'000)));
            env(pay(issuer, borrower, iou(100'000'000)));
            env.close();

            // 13.37% — non-round rate produces a messier minimum.
            BrokerParameters const brokerParams{
                .vaultDeposit = vaultDeposit,
                .debtMax = 0,
                .coverRateMin = TenthBips32{13'370},
                .coverDeposit = 5'000,
                .managementFeeRate = TenthBips16{500},
            };

            BrokerInfo const broker = createVaultAndBroker(env, iou, lender, brokerParams);

            body(
                env,
                Ctx{
                    .issuer = issuer,
                    .lender = lender,
                    .borrower = borrower,
                    .iou = iou,
                    .broker = broker,
                    .brokerParams = brokerParams,
                });
        };

        // Scenario 1 — LoanPay
        //
        // Verify that LoanPay's minimum cover check uses vault scale (not
        // loan scale).  Before the amendment, different loans could produce
        // different fee routing decisions for the same broker-level state.
        // Small vault deposit => vaultScale = -12.
        testcase("LoanPay minimum cover scale consistency");
        {
            struct LoanKeylets
            {
                Keylet tiny;
                Keylet big;
            };

            // Create the tiny + big loans and reduce cover via clawback so
            // that subsequent LoanPay calls hit the minimum-cover boundary.
            // Used by the two pay-and-check sub-tests below so each can run
            // in its own Env.
            auto setupLoansAndClawback = [&](Env& env, Ctx const& c) -> std::optional<LoanKeylets> {
                Asset const asset{c.iou};

                // Create the TINY loan first (while vaultScale is still
                // small).  principal 0.01, 0% interest, 1 payment =>
                // loanScale = vaultScale.
                auto const brokerSle1 = env.le(keylet::loanBroker(c.broker.brokerID));
                if (!BEAST_EXPECT(brokerSle1))
                    return std::nullopt;
                auto const tinyLoanSeq = brokerSle1->at(sfLoanSequence);
                auto const tinyLoanKeylet =
                    keylet::loan(c.broker.brokerID, SeqProxy::rawSequence(tinyLoanSeq));

                env(set(c.borrower, c.broker.brokerID, Number{1, -2}),
                    Sig(sfCounterpartySignature, c.lender),
                    kInterestRate(TenthBips32{0}),
                    kPaymentTotal(1),
                    kPaymentInterval(86400 * 365),
                    Fee(XRP(10)));
                env.close();

                // Create the BIG loan second.  100% annual interest over 20
                // payments pushes totalValueOutstanding high enough that
                // loanScale > vaultScale.
                auto const brokerSle2 = env.le(keylet::loanBroker(c.broker.brokerID));
                if (!BEAST_EXPECT(brokerSle2))
                    return std::nullopt;
                auto const bigLoanSeq = brokerSle2->at(sfLoanSequence);
                auto const bigLoanKeylet =
                    keylet::loan(c.broker.brokerID, SeqProxy::rawSequence(bigLoanSeq));

                env(set(c.borrower, c.broker.brokerID, Number{500}),
                    Sig(sfCounterpartySignature, c.lender),
                    kInterestRate(TenthBips32{100'000}),
                    kPaymentTotal(20),
                    kPaymentInterval(86400 * 365),
                    Fee(XRP(10)));
                env.close();

                // The tiny loan's scale is frozen at the vault's pre-big-loan
                // scale, so it is strictly smaller than the big loan's.
                // After the big loan is created the vault absorbs its value,
                // pushing vaultScale up to match bigLoanScale.
                auto const tinyLoanSle = env.le(tinyLoanKeylet);
                auto const bigLoanSle = env.le(bigLoanKeylet);
                auto const vaultSle = env.le(keylet::vault(c.broker.vaultID));
                if (!BEAST_EXPECT(tinyLoanSle) || !BEAST_EXPECT(bigLoanSle) ||
                    !BEAST_EXPECT(vaultSle))
                    return std::nullopt;
                if (!BEAST_EXPECT(tinyLoanSle->at(sfLoanScale) == -12) ||
                    !BEAST_EXPECT(bigLoanSle->at(sfLoanScale) == -11) ||
                    !BEAST_EXPECT(getVaultScale(vaultSle) == -11))
                    return std::nullopt;

                // Use issuer clawback to reduce cover to the minimum the
                // clawback transactor allows.  Compute the amount as
                // initialCover - expectedCoverAfter so we exercise the exact
                // clawback rather than relying on the transactor to clip
                // down.
                //
                // Before the amendment the clawback minimum is the
                // *unrounded* tenthBipsOfValue — strictly less than the
                // rounded-at-vaultScale minimum LoanPay uses for the big
                // loan.  After the amendment both clawback and LoanPay use
                // the same rounded minimum (via minimumBrokerCover), so
                // cover lands exactly at that threshold.
                Number const expectedCoverAfter = withAmendment ? Number{1330651855688460000, -15}
                                                                : Number{1330651855688458000, -15};
                Number const clawbackAmount =
                    Number{c.brokerParams.coverDeposit} - expectedCoverAfter;

                env(coverClawback(c.issuer),
                    kLoanBrokerId(c.broker.brokerID),
                    kAmount(STAmount{asset, clawbackAmount}));
                env.close();

                auto const brokerSle = env.le(keylet::loanBroker(c.broker.brokerID));
                if (!BEAST_EXPECT(brokerSle) ||
                    !BEAST_EXPECT(brokerSle->at(sfCoverAvailable) == expectedCoverAfter))
                    return std::nullopt;

                return LoanKeylets{.tiny = tinyLoanKeylet, .big = bigLoanKeylet};
            };

            // Pay one loan and report whether the fee went to the broker's
            // pseudo account (the fallback when cover < minimum) rather
            // than to the owner.
            auto feeGoesToPseudo = [&](Env& env, Ctx const& c, Keylet const& loanKeylet) -> bool {
                Asset const asset{c.iou};
                auto const brokerSle = env.le(keylet::loanBroker(c.broker.brokerID));
                if (!BEAST_EXPECT(brokerSle))
                    return false;
                auto const pseudoAcct = Account("pseudo", brokerSle->at(sfAccount));
                auto const pseudoBefore = env.balance(pseudoAcct, c.iou);

                auto const payLoan = env.le(loanKeylet);
                if (!BEAST_EXPECT(payLoan))
                    return false;
                auto const periodicPayment = payLoan->at(sfPeriodicPayment);
                auto const serviceFee = payLoan->at(sfLoanServiceFee);
                std::int32_t const loanScale = payLoan->at(sfLoanScale);

                auto const payment = roundPeriodicPayment(asset, periodicPayment, loanScale);
                auto const payAmt = STAmount{asset, payment + serviceFee};

                env(loan::pay(c.borrower, loanKeylet.key, payAmt), Fee(XRP(10)));
                env.close();

                auto const pseudoAfter = env.balance(pseudoAcct, c.iou);
                return pseudoAfter.number() > pseudoBefore.number();
            };

            // Pay the BIG loan in its own Env so its outcome cannot affect
            // the TINY-loan check.  With the fix, LoanPay and clawback use
            // the same vaultScale minimum (cover == minAtVaultScale =>
            // fee to owner).  Without the fix, LoanPay uses bigLoanScale=-11,
            // rounds up to a larger minimum than what clawback used =>
            // cover < min => fee to pseudo.
            runTest(/*vaultDeposit=*/1'000, [&](Env& env, Ctx const& c) {
                auto const loans = setupLoansAndClawback(env, c);
                if (!loans)
                    return;
                BEAST_EXPECT(feeGoesToPseudo(env, c, loans->big) == !withAmendment);
            });

            // Pay the TINY loan in its own Env.  Fee goes to the owner
            // either way:
            //  - With the fix: LoanPay uses vaultScale=-11 (same as
            //    clawback) => owner.
            //  - Without the fix: LoanPay uses tinyLoanScale=-12, rounds
            //    up at -12 (a no-op) => min == cover => owner.
            runTest(/*vaultDeposit=*/1'000, [&](Env& env, Ctx const& c) {
                auto const loans = setupLoansAndClawback(env, c);
                if (!loans)
                    return;
                BEAST_EXPECT(!feeGoesToPseudo(env, c, loans->tiny));
            });
        }

        // Scenario 2 — LoanBrokerCoverWithdraw
        //
        // Verify that CoverWithdraw's minimum cover check uses vault scale
        // (not scale(debtTotal, asset)).  Before the amendment, CoverWithdraw
        // used:
        //   roundToAsset(asset, tenthBipsOfValue(debt, rate), scale(debt, asset))
        // which could disagree with LoanPay's minimum (which used loanScale).
        //
        // Use a large vault deposit so that vaultScale (from AssetsTotal) is
        // strictly larger than debtScale (from DebtTotal).  With
        // vaultDeposit = 100,000: after the big loan
        //   AssetsTotal ≈ 109,500 → vaultScale = -10
        //   DebtTotal   ≈  10,000 → debtScale  = -11
        // The one-order-of-magnitude gap makes roundToAsset at -10 truncate
        // more aggressively than at -11, exposing the bug.
        testcase("CoverWithdraw minimum cover scale consistency");
        runTest(
            /*vaultDeposit=*/100'000, [&](Env& env, Ctx const& c) {
                Asset const asset{c.iou};

                // Create only the big loan to push DebtTotal up to ~10,000
                // while AssetsTotal stays around 109,500 (dominated by the
                // large vault deposit).
                env(set(c.borrower, c.broker.brokerID, Number{500}),
                    Sig(sfCounterpartySignature, c.lender),
                    kInterestRate(TenthBips32{100'000}),
                    kPaymentTotal(20),
                    kPaymentInterval(86400 * 365),
                    Fee(XRP(10)));
                env.close();

                // Read broker state and compute both old and new minimums.
                auto const brokerSle = env.le(keylet::loanBroker(c.broker.brokerID));
                auto const vaultSle = env.le(keylet::vault(c.broker.vaultID));
                if (!BEAST_EXPECT(brokerSle) || !BEAST_EXPECT(vaultSle))
                    return;

                auto const coverAvail = brokerSle->at(sfCoverAvailable);
                auto const debtTotal = brokerSle->at(sfDebtTotal);
                auto const vaultScale = getVaultScale(vaultSle);
                auto const debtScale = scale(debtTotal, asset);

                // Sanity: debt scale differs from vault scale for this setup.
                BEAST_EXPECT(debtScale < vaultScale);

                auto const oldMin = [&] {
                    NumberRoundModeGuard const mg(Number::RoundingMode::Upward);
                    return roundToAsset(
                        asset,
                        tenthBipsOfValue(debtTotal, TenthBips32{c.brokerParams.coverRateMin}),
                        debtScale);
                }();
                auto const newMin = minimumBrokerCover(
                    debtTotal, TenthBips32{c.brokerParams.coverRateMin}, vaultSle);

                // The new (vaultScale) minimum must be strictly larger than
                // the old (debtScale) minimum — that is the gap the amendment
                // closes.
                Number const expectedNewMin{1330650518688500000, -15};
                Number const expectedOldMin{1330650518688472000, -15};
                BEAST_EXPECT(newMin == expectedNewMin);
                BEAST_EXPECT(oldMin == expectedOldMin);

                // Try to withdraw so that remaining cover lands between the
                // two minimums:  oldMin < target < newMin.
                auto const target = oldMin + (newMin - oldMin) / 2;
                auto const withdrawAmount = STAmount{asset, coverAvail - target};

                if (withAmendment)
                {
                    // CoverWithdraw now uses vaultScale: target < newMin
                    // => FAILS.
                    env(coverWithdraw(c.lender, c.broker.brokerID, withdrawAmount),
                        Ter(tecINSUFFICIENT_FUNDS));
                }
                else
                {
                    // Old CoverWithdraw uses debtScale: target > oldMin
                    // => SUCCEEDS.
                    env(coverWithdraw(c.lender, c.broker.brokerID, withdrawAmount));
                }
                env.close();
            });

        // Scenario 3 — LoanSet
        //
        // Verify that LoanSet's minimum cover check uses vault scale (not the
        // raw unrounded tenthBipsOfValue).  Before the amendment, LoanSet
        // used tenthBipsOfValue(newDebtTotal, coverRateMinimum) (no
        // roundToAsset), while clawback/withdraw used different formulas.
        // After the amendment all use minimumBrokerCover at vaultScale, and
        // rounding at a coarser scale can absorb a tiny debt increase —
        // allowing a loan that would otherwise be rejected.
        testcase("LoanSet minimum cover scale consistency");
        runTest(
            /*vaultDeposit=*/1'000, [&](Env& env, Ctx const& c) {
                // Create the tiny loan (scale -12) AND the big loan (scale
                // -11).  Both loans are needed so that DebtTotal has a full
                // 16-digit mantissa — a "messy" value where roundToAsset at
                // vaultScale actually truncates digits and produces a
                // different result from the raw tenthBipsOfValue.  With only
                // the big loan, DebtTotal has ~4 significant digits and
                // rounding at scale -11 is a no-op, masking the amendment's
                // effect.
                env(set(c.borrower, c.broker.brokerID, Number{1, -2}),
                    Sig(sfCounterpartySignature, c.lender),
                    kInterestRate(TenthBips32{0}),
                    kPaymentTotal(1),
                    kPaymentInterval(86400 * 365),
                    Fee(XRP(10)));
                env.close();

                env(set(c.borrower, c.broker.brokerID, Number{500}),
                    Sig(sfCounterpartySignature, c.lender),
                    kInterestRate(TenthBips32{100'000}),
                    kPaymentTotal(20),
                    kPaymentInterval(86400 * 365),
                    Fee(XRP(10)));
                env.close();

                // Clawback to reduce cover to the clawback transactor's
                // minimum.  Pass the exact amount rather than relying on the
                // transactor to clip down; the setup matches Scenario 1 so
                // the same residual-cover values apply.
                Number const expectedCoverAfter = withAmendment ? Number{1330651855688460000, -15}
                                                                : Number{1330651855688458000, -15};
                Number const clawbackAmount =
                    Number{c.brokerParams.coverDeposit} - expectedCoverAfter;
                env(coverClawback(c.issuer),
                    kLoanBrokerId(c.broker.brokerID),
                    kAmount(c.iou(clawbackAmount)));
                env.close();

                // Verify scales.
                auto const vaultSle = env.le(keylet::vault(c.broker.vaultID));
                if (!BEAST_EXPECT(vaultSle))
                    return;
                auto const vaultScale = getVaultScale(vaultSle);
                BEAST_EXPECT(vaultScale == -11);

                // Now try to create a tiny additional loan.  Principal is
                // 1e-11 (the smallest value that survives the precision
                // check at loanScale = vaultScale = -11), with 0% interest
                // and 1 payment.
                //
                // The tiny debt increase adds ~1.337e-12 to the unrounded
                // minimum.
                // - Without the amendment: the old LoanSet formula rounds
                //   up during tenthBipsOfValue (16-digit Number
                //   normalisation), pushing the minimum past the cover left
                //   by clawback => tecINSUFFICIENT_FUNDS.
                // - With the amendment: minimumBrokerCover rounds at
                //   vaultScale=-11, which absorbs the tiny increase — the
                //   rounded minimum stays the same => tesSUCCESS.
                auto const tinyPrincipal = Number{1, -11};

                if (withAmendment)
                {
                    env(set(c.borrower, c.broker.brokerID, tinyPrincipal),
                        Sig(sfCounterpartySignature, c.lender),
                        kInterestRate(TenthBips32{0}),
                        kPaymentTotal(1),
                        kPaymentInterval(86400 * 365),
                        Fee(XRP(10)));
                }
                else
                {
                    env(set(c.borrower, c.broker.brokerID, tinyPrincipal),
                        Sig(sfCounterpartySignature, c.lender),
                        kInterestRate(TenthBips32{0}),
                        kPaymentTotal(1),
                        kPaymentInterval(86400 * 365),
                        Fee(XRP(10)),
                        Ter(tecINSUFFICIENT_FUNDS));
                }
                env.close();
            });
    }

    void
    testLoanSetRecipientScaleInvariant()
    {
        using namespace jtx;
        using namespace loan;

        auto const runCase = [&](bool coarseBorrower) {
            testcase(
                coarseBorrower ? "LoanSet borrower balance uses coarsest scale"
                               : "LoanSet broker owner balance uses coarsest scale");

            Env env(*this, all_ | featureLendingProtocolV1_1);
            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};

            Number const coarseBalance{100'000'000'000LL};
            Number const regularBalance{100'000'000};
            PrettyAsset const asset = createFundedRippleIouAsset(
                env,
                issuer,
                lender,
                borrower,
                coarseBorrower ? regularBalance : coarseBalance,
                coarseBorrower ? coarseBalance : regularBalance);

            BrokerParameters const brokerParams{
                .vaultDeposit = 1'000'000,
                .debtMax = 0,
                .coverRateMin = TenthBips32{0},
                .coverDeposit = 0,
                .managementFeeRate = TenthBips16{0},
                .coverRateLiquidation = TenthBips32{0},
            };
            BrokerInfo const broker = createVaultAndBroker(env, asset, lender, brokerParams);

            Number const principal{1'012'345, -5};
            Number const originationFee{123'456, -6};
            Account const& recipient = coarseBorrower ? borrower : lender;
            Number const expected = coarseBorrower ? principal : originationFee;
            auto const before = env.balance(recipient, asset);

            if (coarseBorrower)
            {
                env(set(borrower, broker.brokerID, principal),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    kInterestRate(TenthBips32{0}),
                    kPaymentTotal(1),
                    Fee(env.current()->fees().base * 2),
                    Ter(tesSUCCESS));
            }
            else
            {
                env(set(borrower, broker.brokerID, principal),
                    kCounterparty(lender),
                    Sig(sfCounterpartySignature, lender),
                    kLoanOriginationFee(originationFee),
                    kInterestRate(TenthBips32{0}),
                    kPaymentTotal(1),
                    Fee(env.current()->fees().base * 2),
                    Ter(tesSUCCESS));
            }
            env.close();

            auto const after = env.balance(recipient, asset);
            Number const received = after.number() - before.number();
            auto const recipientScale =
                std::max(before.value().exponent(), after.value().exponent());
            auto const vaultScale = broker.vaultScale(env);
            Number const tolerance{1, recipientScale};

            BEAST_EXPECT(recipientScale > vaultScale);
            BEAST_EXPECT(received != expected);
            BEAST_EXPECT(
                abs(roundToAsset(asset, received, recipientScale) -
                    roundToAsset(asset, expected, recipientScale)) <= tolerance);
        };

        runCase(/*coarseBorrower=*/true);
        runCase(/*coarseBorrower=*/false);
    }

    // Under featureLendingProtocolV1_1, ValidLoan::finalize enforces
    //   TotalValueOutstanding >= PrincipalOutstanding + ManagementFeeOutstanding
    // ("interest due is non-negative"). This test drives the transactor
    // through a multi-payment scenario with a non-zero management fee and
    // messy IOU-scale rounding; if any rounding path in LoanPay were to
    // inflate PrincipalOutstanding or ManagementFeeOutstanding relative to
    // TotalValueOutstanding by even one ULP, the invariant would fire and
    // the LoanPay would return tecINVARIANT_FAILED instead of tesSUCCESS.
    void
    testLoanPayInterestDueNonNegativeInvariant()
    {
        testcase("LoanPay interest-due non-negative invariant");

        using namespace jtx;
        using namespace loan;

        Env env(*this, all_ | featureLendingProtocolV1_1);

        Account const issuer{"issuer"};
        Account const lender{"lender"};
        Account const borrower{"borrower"};

        PrettyAsset const iouAsset = createFundedIouAsset(env, issuer, lender, borrower);

        // Default broker params carry managementFeeRate = 100 tenth-bips
        // (1%), which is what makes managementFeeOutstanding accumulate
        // non-trivially through the payment schedule.
        BrokerInfo const broker{createVaultAndBroker(env, iouAsset, lender)};

        auto const loanSetFee = Fee(env.current()->fees().base * 2);
        auto const loanKeylet = nextLoanKeylet(env, broker);

        // Messy interest rate, non-trivial payment count. Values chosen so
        // that periodicPayment and each roundedInterest/managementFee share
        // are unlikely to be representable exactly at loanScale.
        env(set(borrower, broker.brokerID, Number{1'000}),
            Sig(sfCounterpartySignature, lender),
            kInterestRate(TenthBips32{24'346}),
            kPaymentTotal(24),
            kPaymentInterval(86400 * 30),
            loanSetFee);
        env.close();

        auto const payFee = Fee(env.current()->fees().base * 2);
        // Boundary check up front on the freshly-created loan.
        {
            auto const initial = getCurrentState(env, broker, loanKeylet);
            BEAST_EXPECT(
                initial.totalValue >=
                initial.principalOutstanding + initial.managementFeeOutstanding);
        }

        // Six regular scheduled payments. If the invariant fires the
        // Ter(tesSUCCESS) assertion below catches it; the identity check
        // then re-asserts it in the test for a clearer failure message.
        std::uint32_t prevPaymentRemaining = 24;
        for (int i = 0; i < 6; ++i)
        {
            auto const loanSle = env.le(loanKeylet);
            if (!BEAST_EXPECT(loanSle))
                return;
            // Match the amount LoanPay expects for a scheduled payment:
            // periodicPayment rounded at loanScale, plus the flat service
            // fee (0 here by default, but included for robustness).
            auto const payAmount = STAmount{
                iouAsset,
                roundPeriodicPayment(
                    iouAsset, loanSle->at(sfPeriodicPayment), loanSle->at(sfLoanScale)) +
                    loanSle->at(sfLoanServiceFee)};
            env(pay(borrower, loanKeylet.key, payAmount), payFee, Ter(tesSUCCESS));
            env.close();

            auto const state = getCurrentState(env, broker, loanKeylet);
            BEAST_EXPECT(
                state.totalValue >= state.principalOutstanding + state.managementFeeOutstanding);
            BEAST_EXPECT(state.paymentRemaining == prevPaymentRemaining - 1);
            prevPaymentRemaining = state.paymentRemaining;
        }
    }

    // Accounts and ledger entries of a secured loan of createCollateralLoan.
    struct CollateralLoan
    {
        jtx::Account gw{"gateway"};
        jtx::Account lender{"lender"};
        jtx::Account borrower{"borrower"};
        jtx::Account oracleOwner{"oracleOwner"};
        jtx::Account liquidator{"liquidator"};
        Keylet vault{ltVAULT, uint256{}};
        Keylet broker{ltLOAN_BROKER, uint256{}};
        Keylet loan{ltLOAN, uint256{}};
        AccountID pseudo;

        [[nodiscard]] jtx::PrettyAsset
        usd() const
        {
            return jtx::PrettyAsset{gw["USD"]};
        }
    };

    // Sets Oracles 1 to 3 of the oracle owner of cl to quote XRP/USD at price × 10^-1.
    static void
    setXrpPrice(jtx::Env& env, CollateralLoan const& cl, std::uint32_t price, bool create)
    {
        using namespace jtx::oracle;

        auto const baseFee = static_cast<int>(env.current()->fees().base.drops());
        for (std::uint32_t documentID = 1; documentID <= 3; ++documentID)
        {
            if (create)
            {
                Oracle const oracle(
                    env,
                    {.owner = cl.oracleOwner.id(),
                     .documentID = documentID,
                     .series = {{"XRP", "USD", price, 1}},
                     .fee = baseFee});
                continue;
            }
            Oracle oracle(env, {.owner = cl.oracleOwner.id(), .documentID = documentID}, false);
            oracle.set(UpdateArg{.series = {{"XRP", "USD", price, 1}}, .fee = baseFee});
        }
        env.close();
    }

    // Creates a USD vault and a broker with 100 USD of cover taking USD collateral, or XRP priced
    // at 2 USD by three Oracles.
    CollateralLoan
    createCollateralBroker(jtx::Env& env, bool vaultAssetCollateral)
    {
        using namespace jtx;

        CollateralLoan cl;
        auto const usd = cl.usd();
        // OracleSet needs a close time past its 300-second update window.
        env.close(std::chrono::seconds{10'000});
        env.fund(XRP(10'000'000), cl.gw, cl.lender, cl.borrower, cl.oracleOwner, cl.liquidator);
        env.close();
        env(trust(cl.lender, usd(1'000'000'000)));
        env(trust(cl.borrower, usd(1'000'000'000)));
        env(trust(cl.liquidator, usd(1'000'000'000)));
        env(pay(cl.gw, cl.lender, usd(2'000'000)));
        env(pay(cl.gw, cl.borrower, usd(100'000)));
        env(pay(cl.gw, cl.liquidator, usd(1'000)));
        env.close();

        auto const vaultID = createVaultAndBroker(env, usd, cl.lender).vaultID;
        cl.vault = keylet::vault(vaultID);
        auto jv = loan_broker::set(cl.lender, vaultID);
        jv[sfCollateralAsset.jsonName] =
            toJson(vaultAssetCollateral ? Asset{usd.raw()} : Asset{xrpIssue()});
        if (!vaultAssetCollateral)
        {
            setXrpPrice(env, cl, 20, true);
            std::vector<std::pair<AccountID, std::uint32_t>> const oracles{
                {cl.oracleOwner.id(), 1}, {cl.oracleOwner.id(), 2}, {cl.oracleOwner.id(), 3}};
            jv[sfPriceOracles.jsonName] = PriceOraclesField(sfPriceOracles, oracles).value();
            jv[sfPriceMaxAge.jsonName] = 300;
            jv[sfLiquidationBonus.jsonName] = 5'000;
        }
        jv[sfLTVInitial.jsonName] = 50'000;
        jv[sfLTVMaintenance.jsonName] = 70'000;
        jv[sfLTVLiquidation.jsonName] = 80'000;
        jv[sfMarginCallPeriod.jsonName] = 86'400;
        jv[sfCoverRateMinimum.jsonName] = 10'000;
        jv[sfCoverRateLiquidation.jsonName] = 100'000;
        cl.broker = keylet::loanBroker(cl.lender.id(), SeqProxy::rawSequence(env.seq(cl.lender)));
        env(jv);
        env.close();
        env(loan_broker::coverDeposit(cl.lender, cl.broker.key, usd(100).value()));
        env.close();

        if (auto const brokerSle = env.le(cl.broker); BEAST_EXPECT(brokerSle))
            cl.pseudo = brokerSle->at(sfAccount);
        return cl;
    }

    // Creates the broker of createCollateralBroker and a 500 USD loan to the borrower posting
    // 1,000 of its collateral asset.
    CollateralLoan
    createCollateralLoan(jtx::Env& env, bool vaultAssetCollateral)
    {
        using namespace jtx;

        auto cl = createCollateralBroker(env, vaultAssetCollateral);
        STAmount const collateral =
            vaultAssetCollateral ? cl.usd()(1'000).value() : XRP(1'000).value();
        auto const brokerSle = env.le(cl.broker);
        if (!BEAST_EXPECT(brokerSle))
            return cl;
        cl.loan = keylet::loan(cl.broker.key, SeqProxy::rawSequence(brokerSle->at(sfLoanSequence)));
        auto loanJv = loan::set(cl.borrower, cl.broker.key, Number{500});
        loanJv[sfCollateralAmount.jsonName] = collateral.getJson(JsonOptions::Values::None);
        env(loanJv,
            Sig(sfCounterpartySignature, cl.lender),
            loan::kPaymentTotal(12),
            loan::kPaymentInterval(600),
            Fee(env.current()->fees().base * 2));
        env.close();
        BEAST_EXPECT(env.le(cl.loan));
        return cl;
    }

    // Defaults the Loan of cl after its first payment and grace period have passed.
    void
    defaultCollateralLoan(jtx::Env& env, CollateralLoan const& cl)
    {
        env.close(std::chrono::seconds{2'000});
        env(jtx::loan::manage(cl.lender, cl.loan.key, tfLoanDefault));
        env.close();
        auto const loan = env.le(cl.loan);
        BEAST_EXPECT(loan && loan->isFlag(lsfLoanDefault));
    }

    // A LoanPay or LoanManage by account on the Loan of cl with flags and amount.
    static STTx
    loanTx(
        TxType type,
        AccountID const& account,
        CollateralLoan const& cl,
        std::uint32_t flags,
        std::optional<STAmount> const& amount = std::nullopt)
    {
        return STTx{type, [&](STObject& tx) {
                        tx.setAccountID(sfAccount, account);
                        tx.setFieldH256(sfLoanID, cl.loan.key);
                        tx.setFieldU32(sfFlags, flags);
                        if (amount)
                            tx.setFieldAmount(sfAmount, *amount);
                    }};
    }

    // Applies mutate to a view of the open ledger of env as tx, runs the invariant checks twice,
    // and expects the results of expected and, when given, message in the log.
    void
    checkMutation(
        jtx::Env& env,
        STTx const& tx,
        std::function<void(ApplyView&)> const& mutate,
        std::pair<TER, TER> const& expected,
        std::optional<std::string> const& message,
        std::source_location const& loc = std::source_location::current())
    {
        OpenView ov{*env.current()};
        test::StreamSink sink{beast::Severity::Warning};
        beast::Journal const jlog{sink};
        ApplyContext ac{env.app(), ov, tx, tesSUCCESS, env.current()->fees().base, TapNone, jlog};
        CurrentTransactionRulesGuard const rulesGuard(ov.rules());
        mutate(ac.view());

        auto transactor = makeTransactor(ac);
        if (!BEAST_EXPECT(transactor))
            return;
        TER result = tesSUCCESS;
        for (TER const want : {expected.first, expected.second})
        {
            result =
                transactor->checkInvariants(result, XRPAmount{}, Transactor::InvariantScope::Full);
            expect(
                result == want,
                "expected: " + transToken(want) + " got: " + transToken(result),
                loc.file_name(),
                loc.line());
        }
        if (message)
            expect(sink.messages().str().contains(*message), *message, loc.file_name(), loc.line());
    }

    // Expects mutate under tx to fail the invariant checks with message.
    void
    expectInvariantFailure(
        jtx::Env& env,
        STTx const& tx,
        std::function<void(ApplyView&)> const& mutate,
        std::string const& message,
        std::source_location const& loc = std::source_location::current())
    {
        checkMutation(env, tx, mutate, {tecINVARIANT_FAILED, tefINVARIANT_FAILED}, message, loc);
    }

    // Adds drops to the XRP balance of account.
    static void
    addXrp(ApplyView& view, AccountID const& account, std::int64_t drops)
    {
        auto const sle = view.peek(keylet::account(account));
        sle->setFieldAmount(sfBalance, sle->getFieldAmount(sfBalance) + XRPAmount{drops});
        view.update(sle);
    }

    // Sets the sfCollateralAmount of the Loan of cl.
    static void
    setCollateral(ApplyView& view, CollateralLoan const& cl, STAmount const& amount)
    {
        auto const loan = view.peek(cl.loan);
        loan->at(sfCollateralAmount) = amount;
        view.update(loan);
    }

    // Adds value to the USD that account holds on its trust line with the gateway of cl.
    static void
    addUsd(ApplyView& view, CollateralLoan const& cl, AccountID const& account, Number const& value)
    {
        auto const line = view.peek(keylet::trustLine(account, cl.usd().raw().get<Issue>()));
        STAmount const balance = line->getFieldAmount(sfBalance);
        Number const credit = account < cl.gw.id() ? value : -value;
        line->setFieldAmount(sfBalance, balance + STAmount{balance.asset(), credit});
        view.update(line);
    }

    // Rewrites every quote of Oracles 1 to 3 of the oracle owner of cl to price × 10^-scale.
    static void
    setOracleQuotes(
        ApplyView& view,
        CollateralLoan const& cl,
        std::uint64_t price,
        std::uint8_t scale)
    {
        for (std::uint32_t documentID = 1; documentID <= 3; ++documentID)
        {
            auto const oracle = view.peek(keylet::oracle(cl.oracleOwner.id(), documentID));
            STArray series = oracle->getFieldArray(sfPriceDataSeries);
            for (auto& entry : series)
            {
                entry.setFieldU64(sfAssetPrice, price);
                entry.setFieldU8(sfScale, scale);
            }
            oracle->setFieldArray(sfPriceDataSeries, series);
            view.update(oracle);
        }
    }

    // Marks the ledger entry at keylet modified without changing it.
    static void
    touch(ApplyView& view, Keylet const& keylet)
    {
        view.update(view.peek(keylet));
    }

    // Inserts a second LoanBroker of the lender of cl on its Vault and pseudo-account.
    static void
    insertBroker(ApplyView& view, CollateralLoan const& cl)
    {
        auto const original = view.read(cl.broker);
        auto const broker =
            std::make_shared<SLE>(keylet::loanBroker(cl.lender.id(), SeqProxy::rawSequence(999)));
        broker->at(sfVaultID) = original->at(sfVaultID);
        broker->at(sfAccount) = original->at(sfAccount);
        broker->at(sfOwner) = original->at(sfOwner);
        view.insert(broker);
    }

    // The sfRecoveryVault and sfRecoveryCover of the Loan of cl.
    static std::pair<Number, Number>
    recoveryClaimsOf(jtx::Env& env, CollateralLoan const& cl)
    {
        auto const loan = env.le(cl.loan);
        if (!loan)
            return {Number{}, Number{}};
        return {
            loan->at(~sfRecoveryVault).value_or(Number{}),
            loan->at(~sfRecoveryCover).value_or(Number{})};
    }

    void
    testCollateralBalanceInvariant()
    {
        testcase("Loan collateral invariant 1: pseudo-account balance follows the Loans");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const deposit =
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, XRP(1).value());

        testcase("Loan collateral invariant 1: collateral moved with the balance");
        checkMutation(
            env,
            deposit,
            [&](ApplyView& view) {
                setCollateral(view, cl, XRP(1'001).value());
                addXrp(view, cl.borrower.id(), -1'000'000);
                addXrp(view, cl.pseudo, 1'000'000);
            },
            {tesSUCCESS, tesSUCCESS},
            std::nullopt);

        testcase("Loan collateral invariant 1: collateral without the balance");
        expectInvariantFailure(
            env,
            deposit,
            [&](ApplyView& view) { setCollateral(view, cl, XRP(1'001).value()); },
            "Loan Broker collateral balance change differs from its Loans and cover");
    }

    void
    testCollateralBalanceInvariantVaultAsset()
    {
        testcase("Loan collateral invariant 1: vault-asset collateral balance");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, true);
        auto const usd = cl.usd();

        // The pseudo-account's USD rises with no collateral or cover beside it.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, usd(10).value()),
            [&](ApplyView& view) {
                auto const line = view.peek(keylet::trustLine(cl.pseudo, usd.raw().get<Issue>()));
                STAmount const balance = line->getFieldAmount(sfBalance);
                Number const credit = cl.pseudo < cl.gw.id() ? Number{10} : Number{-10};
                line->setFieldAmount(sfBalance, balance + STAmount{balance.asset(), credit});
                view.update(line);
            },
            "Loan Broker collateral balance change differs from its Loans and cover");
    }

    void
    testCollateralCoverAboveBalanceInvariant()
    {
        testcase("Loan collateral: cover above the pseudo-account balance");

        using namespace jtx;

        // Without fixCleanup3_1_3 only a broker taking collateral checks the cover against the
        // balance from above.
        Env env(*this, all_ - fixCleanup3_1_3);
        auto const cl = createCollateralLoan(env, true);
        auto const usd = cl.usd();

        // Moving 1,001 USD of collateral into cover keeps the deltas equal and puts the cover
        // 1 USD above the pseudo-account's USD.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                setCollateral(view, cl, usd(-1).value());
                auto const broker = view.peek(cl.broker);
                broker->at(sfCoverAvailable) += Number{1'001};
                view.update(broker);
            },
            "Loan Broker cover available is greater than pseudo-account asset balance");
    }

    void
    testCollateralCoverOneUnitAboveBalance()
    {
        testcase("Loan collateral: cover one unit of the line above the balance");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, true);
        auto const usd = cl.usd();
        auto const line = env.le(keylet::trustLine(cl.pseudo, usd.raw().get<Issue>()));
        if (!BEAST_EXPECT(line))
            return;
        Number const unit{1, line->getFieldAmount(sfBalance).exponent()};

        // Moving 1,000 USD of collateral and one unit more into cover keeps the deltas equal and
        // puts the cover one unit of the line above the pseudo-account's USD.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                setCollateral(view, cl, STAmount{usd.raw(), -unit});
                auto const broker = view.peek(cl.broker);
                broker->at(sfCoverAvailable) += Number{1'000} + unit;
                view.update(broker);
            },
            "Loan Broker cover available is greater than pseudo-account asset balance");
    }

    void
    testCollateralLineMoveExact()
    {
        testcase("Loan collateral invariant 1: the Loan records what the line moves");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, true);
        auto const usd = cl.usd();
        auto const line = env.le(keylet::trustLine(cl.pseudo, usd.raw().get<Issue>()));
        if (!BEAST_EXPECT(line))
            return;
        Number const unit{1, line->getFieldAmount(sfBalance).exponent()};
        auto const deposit =
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, usd(1).value());
        // The pseudo-account's line rises by lineUnits units and the Loan records loanUnits more.
        auto const move = [&cl, &usd, unit](int lineUnits, int loanUnits) {
            return [&cl, &usd, unit, lineUnits, loanUnits](ApplyView& view) {
                setCollateral(view, cl, STAmount{usd.raw(), Number{1'000} + unit * loanUnits});
                addUsd(view, cl, cl.pseudo, unit * lineUnits);
            };
        };

        testcase("Loan collateral invariant 1: the Loan records the line's move");
        checkMutation(env, deposit, move(1, 1), {tesSUCCESS, tesSUCCESS}, std::nullopt);

        testcase("Loan collateral invariant 1: the Loan records more than the line moves");
        expectInvariantFailure(
            env,
            deposit,
            move(1, 2),
            "Loan Broker collateral balance change differs from its Loans and cover");

        // The deposit changes one field, which rounds once, so the Loan records less than the line
        // moves by less than one unit of the line.
        testcase("Loan collateral invariant 1: the Loan records one unit less");
        expectInvariantFailure(
            env,
            deposit,
            move(2, 1),
            "Loan Broker collateral balance change differs from its Loans and cover");

        // Two changed fields, the Loan's collateral and the cover, round once each.
        auto const manage = loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0);
        auto const both = [&cl, &usd, unit](int lineUnits) {
            return [&cl, &usd, unit, lineUnits](ApplyView& view) {
                setCollateral(view, cl, STAmount{usd.raw(), Number{1'000} + unit});
                auto const broker = view.peek(cl.broker);
                broker->at(sfCoverAvailable) += unit;
                view.update(broker);
                addUsd(view, cl, cl.pseudo, unit * lineUnits);
            };
        };
        testcase("Loan collateral invariant 1: two fields record one unit less");
        checkMutation(env, manage, both(3), {tesSUCCESS, tesSUCCESS}, std::nullopt);

        testcase("Loan collateral invariant 1: two fields record two units less");
        expectInvariantFailure(
            env,
            manage,
            both(4),
            "Loan Broker collateral balance change differs from its Loans and cover");
    }

    void
    testCollateralDefaultClaimsInvariant()
    {
        testcase("Loan collateral invariant 2: default with collateral sets claims");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, tfLoanDefault),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->setFlag(lsfLoanDefault);
                view.update(loan);
            },
            "defaulted Loan holds collateral without recovery claims");
    }

    void
    testCollateralClaimIncreaseInvariant()
    {
        testcase("Loan collateral invariant 2: a recovery claim never increases");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) += Number{1};
                view.update(loan);
            },
            "Loan recovery claim increased");
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryCover) += Number{1};
                view.update(loan);
            },
            "Loan recovery claim increased");
    }

    void
    testCollateralCoverClaimOrderInvariant()
    {
        testcase("Loan collateral invariant 2: the cover's claim falls after the vault's");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);
        if (auto const loan = env.le(cl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfRecoveryVault) > beast::kZero);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryCover) -= Number{10};
                view.update(loan);
            },
            "Loan cover recovery claim fell before the vault's");
    }

    void
    testCollateralMarginCallInvariant()
    {
        testcase("Loan collateral invariant 3: margin call on a defaulted loan");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfMarginCallTime) = 1;
                view.update(loan);
            },
            "Loan margin call on a repaid or defaulted Loan or one without collateral");
    }

    void
    testCollateralSeizureInvariant()
    {
        testcase("Loan collateral invariant 4: seizure bounded by repayment and bonus");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // 100 XRP leaves the Loan for the liquidator, who pays nothing.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(100).value()),
            [&](ApplyView& view) {
                setCollateral(view, cl, XRP(900).value());
                addXrp(view, cl.pseudo, -100'000'000);
                addXrp(view, cl.liquidator.id(), 100'000'000);
            },
            "liquidation seized more collateral than its repayment and bonus");
    }

    void
    testCollateralMoveBrokerInvariant()
    {
        testcase("Loan collateral invariant 5: a withdrawal changes no LoanBroker field");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralWithdraw, XRP(1).value()),
            [&](ApplyView& view) {
                auto const broker = view.peek(cl.broker);
                broker->setFieldVL(sfData, Blob{0x01});
                view.update(broker);
            },
            "collateral deposit or withdrawal changed a Vault or LoanBroker");
    }

    void
    testCollateralMoveVaultInvariant()
    {
        testcase("Loan collateral invariant 5: a deposit changes no Vault field");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, XRP(1).value()),
            [&](ApplyView& view) {
                auto const vault = view.peek(cl.vault);
                vault->setFieldVL(sfData, Blob{0x01});
                view.update(vault);
            },
            "collateral deposit or withdrawal changed a Vault or LoanBroker");
    }

    void
    testCollateralRecoveryInvariant()
    {
        testcase("Loan collateral invariant 6: recovery credits what the claims lose");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        // The vault's claim falls by 10 USD and the Vault receives nothing.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value()),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) -= Number{10};
                view.update(loan);
            },
            "recovery credit differs from the fall in its claim");
    }

    void
    testCollateralMovesUnderLendingV11()
    {
        testcase("Loan collateral moves pass the Loan invariants of LendingProtocolV1_1");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        auto const cl = createCollateralLoan(env, false);

        env(loan::pay(cl.borrower, cl.loan.key, XRP(10).value(), tfLoanCollateralDeposit));
        env.close();
        env(loan::pay(cl.borrower, cl.loan.key, XRP(10).value(), tfLoanCollateralWithdraw));
        env.close();

        // At 0.6 USD per XRP the 500 USD loan on 1,000 XRP is above the liquidation line; the
        // liquidation only reduces principal.
        env.close(std::chrono::seconds{20});
        setXrpPrice(env, cl, 6, false);
        auto const before = env.le(cl.loan);
        env(loan::pay(cl.liquidator, cl.loan.key, cl.usd()(100).value(), tfLoanLiquidate),
            Fee(env.current()->fees().base * 20));
        env.close();
        auto const after = env.le(cl.loan);
        if (BEAST_EXPECT(before && after))
        {
            BEAST_EXPECT(after->at(sfPaymentRemaining) == before->at(sfPaymentRemaining));
            BEAST_EXPECT(after->at(sfPrincipalOutstanding) < before->at(sfPrincipalOutstanding));
        }
    }

    void
    testCollateralSeizedMarginCall()
    {
        testcase("Loan collateral invariant 3: a liquidation seizing all collateral");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // At 0.4 USD per XRP the 1,000 XRP are worth less than the 500 USD debt.
        env.close(std::chrono::seconds{20});
        setXrpPrice(env, cl, 4, false);
        env(loan::manage(cl.lender, cl.loan.key, tfLoanMarginCall));
        env.close();
        if (auto const loan = env.le(cl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->isFieldPresent(sfMarginCallTime));

        env(loan::pay(cl.liquidator, cl.loan.key, cl.usd()(1'000).value(), tfLoanLiquidate),
            Fee(env.current()->fees().base * 20));
        env.close();

        if (auto const loan = env.le(cl.loan); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(sfCollateralAmount) == XRP(0).value());
            BEAST_EXPECT(loan->at(sfPaymentRemaining) > 0);
            BEAST_EXPECT(!loan->isFieldPresent(sfMarginCallTime));
        }
    }

    void
    testCollateralFieldRemovedInvariant()
    {
        testcase("Loan collateral invariant 1: CollateralAmount removed from a Loan");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // The 1,000 XRP stay with the pseudo-account while the Loan's CollateralAmount goes.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->makeFieldAbsent(sfCollateralAmount);
                view.update(loan);
            },
            "Loan Broker collateral balance change differs from its Loans and cover");
    }

    void
    testBrokerZeroOwnerDirectoryInvariant()
    {
        testcase("LoanBroker with zero OwnerCount: directory pages");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const manage = loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0);

        // Sets the broker's OwnerCount to 0 and field of its pseudo-account's directory root.
        auto const zeroOwnerWith = [&](SF_UINT64 const& field, std::uint64_t page) {
            return [&cl, f = &field, page](ApplyView& view) {
                auto const broker = view.peek(cl.broker);
                broker->at(sfOwnerCount) = 0;
                view.update(broker);
                auto const dir = view.peek(keylet::ownerDir(cl.pseudo));
                dir->setFieldU64(*f, page);
                view.update(dir);
            };
        };

        expectInvariantFailure(
            env,
            manage,
            zeroOwnerWith(sfIndexPrevious, 1),
            "Loan Broker with zero OwnerCount has multiple directory pages");
        expectInvariantFailure(
            env,
            manage,
            zeroOwnerWith(sfIndexNext, 1),
            "Loan Broker with zero OwnerCount has multiple directory pages");

        // A link to page 0 is a single page and passes the page check; the Loan in the root then
        // fails the entry check.
        expectInvariantFailure(
            env,
            manage,
            zeroOwnerWith(sfIndexNext, 0),
            "Loan Broker with zero OwnerCount has an unexpected entry in the directory");
        expectInvariantFailure(
            env,
            manage,
            zeroOwnerWith(sfIndexPrevious, 0),
            "Loan Broker with zero OwnerCount has an unexpected entry in the directory");
    }

    void
    testLiquidationMissingLoanInvariant()
    {
        testcase("Loan collateral invariant 4: liquidation of a missing Loan");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // Preclaim refuses the Loan; the invariants then see only the fee and pass.
        env(loan::pay(cl.liquidator, uint256{1}, cl.usd()(100).value(), tfLoanLiquidate),
            Fee(env.current()->fees().base * 20),
            Ter(tecNO_ENTRY));
        env.close();
    }

    void
    testLiquidationDelegatedFeeInvariant()
    {
        testcase("Loan collateral invariant 4: a delegated liquidation's fee");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // The delegate pays the fee, so the liquidator's 100 XRP are all seized collateral.
        STTx const tx{ttLOAN_PAY, [&](STObject& obj) {
                          obj.setAccountID(sfAccount, cl.liquidator.id());
                          obj.setAccountID(sfDelegate, cl.lender.id());
                          obj.setFieldH256(sfLoanID, cl.loan.key);
                          obj.setFieldU32(sfFlags, tfLoanLiquidate);
                          obj.setFieldAmount(sfAmount, cl.usd()(100).value());
                      }};
        expectInvariantFailure(
            env,
            tx,
            [&](ApplyView& view) {
                setCollateral(view, cl, XRP(900).value());
                addXrp(view, cl.pseudo, -100'000'000);
                addXrp(view, cl.liquidator.id(), 100'000'000);
            },
            "liquidation seized more collateral than its repayment and bonus");
    }

    void
    testSeizureAboveCreditInvariant()
    {
        testcase("Loan collateral invariant 4: a seizure priced above what was paid");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // 5.25 XRP is what 10 USD buys at 2 USD per XRP with the 5 % bonus; the liquidator pays
        // 9.999 USD, as when a Vault credit rounds down at a scale of -3.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value()),
            [&](ApplyView& view) {
                setCollateral(view, cl, XRP(1'000).value() - XRPAmount{5'250'000});
                addXrp(view, cl.pseudo, -5'250'000);
                addXrp(view, cl.liquidator.id(), 5'250'000);
                addUsd(view, cl, cl.liquidator.id(), Number{-9'999, -3});
                addUsd(view, cl, cl.borrower.id(), Number{9'999, -3});
                touch(view, cl.vault);
            },
            "liquidation seized more collateral than its repayment and bonus");
    }

    void
    testLiquidationWithoutPriceInvariant()
    {
        testcase("Loan collateral invariant 4: a seizure while no Oracle prices the collateral");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(100).value()),
            [&](ApplyView& view) {
                setOracleQuotes(view, cl, 0, 1);
                setCollateral(view, cl, XRP(900).value());
                addXrp(view, cl.pseudo, -100'000'000);
                addXrp(view, cl.liquidator.id(), 100'000'000);
            },
            "liquidation seized collateral without a price");
    }

    void
    testLiquidationUnrepresentableBoundInvariant()
    {
        testcase("Loan collateral invariant 4: a bound no XRP amount can hold");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // At 10^-20 USD per XRP the 10 USD paid bounds the seizure above any XRP amount, so the
        // 100 XRP received are within it.
        checkMutation(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value()),
            [&](ApplyView& view) {
                setOracleQuotes(view, cl, 1, 20);
                addXrp(view, cl.borrower.id(), -100'000'000);
                addXrp(view, cl.liquidator.id(), 100'000'000);
                addUsd(view, cl, cl.liquidator.id(), Number{-10});
                addUsd(view, cl, cl.borrower.id(), Number{10});
                touch(view, cl.vault);
            },
            {tesSUCCESS, tesSUCCESS},
            std::nullopt);
    }

    // Liquidates the Loan of cl by its borrower with 1,000 USD and returns the Loan after.
    static SLE::const_pointer
    liquidateByBorrower(jtx::Env& env, CollateralLoan const& cl)
    {
        using namespace jtx;

        env(loan::pay(cl.borrower, cl.loan.key, cl.usd()(1'000).value(), tfLoanLiquidate),
            Fee(env.current()->fees().base * 20));
        env.close();
        return env.le(cl.loan);
    }

    void
    testSelfLiquidationSettledInvariant()
    {
        testcase("Loan collateral invariant 4: a borrower settling its own Loan");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // Past the grace period the liquidation settles the Loan and returns the surplus XRP.
        env.close(std::chrono::seconds{2'000});
        setXrpPrice(env, cl, 20, false);
        if (auto const loan = liquidateByBorrower(env, cl); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(loan->at(sfCollateralAmount) == XRP(0).value());
        }
    }

    void
    testSelfLiquidationAllSeizedInvariant()
    {
        testcase("Loan collateral invariant 4: a borrower seizing all its collateral");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // At 0.4 USD per XRP the 1,000 XRP are worth less than the 500 USD debt.
        env.close(std::chrono::seconds{20});
        setXrpPrice(env, cl, 4, false);
        if (auto const loan = liquidateByBorrower(env, cl); BEAST_EXPECT(loan))
        {
            BEAST_EXPECT(loan->at(sfPaymentRemaining) > 0);
            BEAST_EXPECT(loan->at(sfCollateralAmount) == XRP(0).value());
        }
    }

    void
    testSelfLiquidationDefaultRecoveredInvariant()
    {
        testcase("Loan collateral invariant 4: a borrower repaying its defaulted Loan's claims");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        setXrpPrice(env, cl, 20, false);
        if (auto const loan = liquidateByBorrower(env, cl); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfCollateralAmount) == XRP(0).value());
        auto const [vaultClaim, coverClaim] = recoveryClaimsOf(env, cl);
        BEAST_EXPECT(vaultClaim == beast::kZero && coverClaim == beast::kZero);
    }

    void
    testSelfLiquidationDefaultAllSeizedInvariant()
    {
        testcase("Loan collateral invariant 4: a borrower seizing all of its defaulted collateral");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        // At 0.1 USD per XRP the 1,000 XRP repay part of the claims.
        setXrpPrice(env, cl, 1, false);
        if (auto const loan = liquidateByBorrower(env, cl); BEAST_EXPECT(loan))
            BEAST_EXPECT(loan->at(sfCollateralAmount) == XRP(0).value());
        auto const [vaultClaim, coverClaim] = recoveryClaimsOf(env, cl);
        BEAST_EXPECT(vaultClaim + coverClaim > beast::kZero);
    }

    void
    testBrokerDeleteWithoutVaultInvariant()
    {
        testcase("LoanBroker deleted with DebtTotal and no Vault");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            STTx{
                ttLOAN_BROKER_DELETE,
                [&](STObject& obj) {
                    obj.setAccountID(sfAccount, cl.lender.id());
                    obj.setFieldH256(sfLoanBrokerID, cl.broker.key);
                }},
            [&](ApplyView& view) {
                view.erase(view.peek(cl.broker));
                view.erase(view.peek(cl.vault));
            },
            "Loan Broker deleted with non-zero debt total");
    }

    void
    testBrokerNegativeTotalsInvariant()
    {
        testcase("LoanBroker DebtTotal and CoverAvailable never negative");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const manage = loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0);

        // Sets field of the broker to -1.
        auto const negative = [&](SF_NUMBER const& field) {
            return [&cl, f = &field](ApplyView& view) {
                auto const broker = view.peek(cl.broker);
                broker->at(*f) = Number{-1};
                view.update(broker);
            };
        };
        expectInvariantFailure(
            env, manage, negative(sfDebtTotal), "Loan Broker debt total is negative");
        expectInvariantFailure(
            env, manage, negative(sfCoverAvailable), "Loan Broker cover available is negative");
    }

    void
    testCollateralBrokerDelete()
    {
        testcase("LoanBroker taking collateral deleted");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralBroker(env, true);

        env(loan_broker::del(cl.lender, cl.broker.key));
        env.close();
        BEAST_EXPECT(!env.le(cl.broker));
    }

    void
    testCollateralClearedClaimCreditInvariant()
    {
        testcase("Loan collateral invariant 6: a cleared claim credits at most its fall");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);
        Number const vaultClaim = recoveryClaimsOf(env, cl).first;
        BEAST_EXPECT(vaultClaim > beast::kZero);
        auto const liquidation =
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(1'000).value());

        // Clears the vault's claim and credits the Vault credit.
        auto const clearVaultClaim = [&cl](Number const& credit) {
            return [&cl, credit](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) = Number{};
                view.update(loan);
                auto const vault = view.peek(cl.vault);
                vault->at(sfAssetsAvailable) += credit;
                view.update(vault);
            };
        };
        expectInvariantFailure(
            env,
            liquidation,
            clearVaultClaim(vaultClaim + Number{1}),
            "recovery credit differs from the fall in its claim");
        expectInvariantFailure(
            env,
            liquidation,
            clearVaultClaim(Number{-1}),
            "recovery credit differs from the fall in its claim");
    }

    void
    testCollateralMarginCallStateInvariant()
    {
        testcase(
            "Loan collateral invariant 3: margin call on a loan without collateral, repaid or "
            "flagged defaulted");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const manage = loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, 0);

        expectInvariantFailure(
            env,
            manage,
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfCollateralAmount) = XRP(0).value();
                loan->at(sfMarginCallTime) = 1;
                view.update(loan);
            },
            "Loan margin call on a repaid or defaulted Loan or one without collateral");
        expectInvariantFailure(
            env,
            manage,
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfPaymentRemaining) = 0;
                loan->at(sfMarginCallTime) = 1;
                view.update(loan);
            },
            "Loan margin call on a repaid or defaulted Loan or one without collateral");
        expectInvariantFailure(
            env,
            manage,
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->setFlag(lsfLoanDefault);
                loan->at(sfMarginCallTime) = 1;
                view.update(loan);
            },
            "Loan margin call on a repaid or defaulted Loan or one without collateral");
    }

    void
    testCollateralDefaultWithoutBrokerInvariant()
    {
        testcase("Loan collateral invariant 6: a default whose Loan names no LoanBroker");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);

        // ValidLoan leaves the missing LoanBroker to ValidLoanBroker.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, tfLoanDefault),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->setFlag(lsfLoanDefault);
                loan->at(sfLoanBrokerID) = uint256{1};
                view.update(loan);
            },
            "Loan Broker missing");
    }

    void
    testCollateralDefaultVaultAssetInvariant()
    {
        testcase("Loan collateral invariant 6: a default keeping vault-asset collateral");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, true);

        // Collateral in the vault asset may stay with a defaulted Loan without claims.
        checkMutation(
            env,
            loanTx(ttLOAN_MANAGE, cl.lender.id(), cl, tfLoanDefault),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->setFlag(lsfLoanDefault);
                view.update(loan);
            },
            {tesSUCCESS, tesSUCCESS},
            std::nullopt);
    }

    // Moves one XRP of the borrower of cl into the collateral of its Loan.
    static void
    depositXrp(ApplyView& view, CollateralLoan const& cl)
    {
        setCollateral(view, cl, jtx::XRP(1'001).value());
        addXrp(view, cl.borrower.id(), -1'000'000);
        addXrp(view, cl.pseudo, 1'000'000);
    }

    void
    testCollateralDepositDefaultedInvariant()
    {
        testcase("Loan collateral invariant 9: a deposit to a defaulted loan");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        // Only a liquidation is checked against the recovery credits.
        checkMutation(
            env,
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, XRP(1).value()),
            [&](ApplyView& view) { depositXrp(view, cl); },
            {tesSUCCESS, tesSUCCESS},
            std::nullopt);
    }

    void
    testCollateralRecoveryCreatedBrokerInvariant()
    {
        testcase("Loan collateral invariant 9: a LoanBroker created in a liquidation");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        // A LoanBroker created in the transaction credits nothing to the Vault's claim.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value()),
            [&](ApplyView& view) {
                insertBroker(view, cl);
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) -= Number{10};
                view.update(loan);
            },
            "recovery credit differs from the fall in its claim");
    }

    void
    testCollateralLiquidationWithoutBrokerInvariant()
    {
        testcase("Loan collateral invariant 9: a liquidation whose Loan names no LoanBroker");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);

        // ValidLoan leaves the missing LoanBroker to ValidLoanBroker.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value()),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfLoanBrokerID) = uint256{1};
                view.update(loan);
            },
            "Loan Broker missing");
    }

    void
    testCollateralCoverCreditInvariant()
    {
        testcase("Loan collateral invariant 9: the cover's claim falls without a cover credit");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);
        auto const [vaultClaim, coverClaim] = recoveryClaimsOf(env, cl);
        BEAST_EXPECT(coverClaim > Number{1});

        // The Vault's claim is repaid in full; the cover's then falls by 1 USD with no credit.
        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(1'000).value()),
            [&, vaultClaim = vaultClaim](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) = Number{};
                loan->at(sfRecoveryCover) -= Number{1};
                view.update(loan);
                auto const vault = view.peek(cl.vault);
                vault->at(sfAssetsAvailable) += vaultClaim;
                view.update(vault);
            },
            "recovery credit differs from the fall in its claim");

        // The cover's claim falls by 1 USD and the cover rises by creditUnits units of its last
        // digit less, or more when negative.
        auto const unit = [&] {
            auto const broker = env.le(cl.broker);
            STAmount const cover{
                cl.usd().raw(), broker ? Number{broker->at(sfCoverAvailable)} + 1 : Number{}};
            return Number{1, cover.exponent()};
        }();
        auto const coverShort = [&, vaultClaim = vaultClaim](int units) {
            return [&, vaultClaim, units](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) = Number{};
                loan->at(sfRecoveryCover) -= Number{1};
                view.update(loan);
                auto const vault = view.peek(cl.vault);
                vault->at(sfAssetsAvailable) += vaultClaim;
                vault->at(sfAssetsTotal) += vaultClaim;
                view.update(vault);
                addUsd(view, cl, vault->at(sfAccount), vaultClaim);
                auto const broker = view.peek(cl.broker);
                broker->at(sfCoverAvailable) += Number{1} - unit * units;
                view.update(broker);
                addUsd(view, cl, cl.pseudo, Number{1} - unit * units);
            };
        };
        auto const liquidation =
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(1'000).value());

        testcase("Loan collateral invariant 9: the cover rises one unit less than its claim falls");
        checkMutation(env, liquidation, coverShort(1), {tesSUCCESS, tesSUCCESS}, std::nullopt);

        testcase(
            "Loan collateral invariant 9: the cover rises two units less than its claim falls");
        expectInvariantFailure(
            env, liquidation, coverShort(2), "recovery credit differs from the fall in its claim");

        testcase("Loan collateral invariant 9: the cover rises more than its claim falls");
        expectInvariantFailure(
            env, liquidation, coverShort(-1), "recovery credit differs from the fall in its claim");
    }

    void
    testCollateralVaultCreditInvariant()
    {
        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        defaultCollateralLoan(env, cl);
        BEAST_EXPECT(recoveryClaimsOf(env, cl).first > Number{10});

        // The Vault's claim falls by 10 USD and AssetsAvailable, AssetsTotal and the Vault
        // pseudo-account's USD rise by units units of AssetsAvailable's last digit less, or more
        // when negative.
        auto const unit = [&] {
            auto const vault = env.le(cl.vault);
            STAmount const available{
                cl.usd().raw(), vault ? Number{vault->at(sfAssetsAvailable)} + 10 : Number{}};
            return Number{1, available.exponent()};
        }();
        auto const vaultShort = [&](int units) {
            return [&, units](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfRecoveryVault) -= Number{10};
                view.update(loan);
                Number const credit = Number{10} - unit * units;
                auto const vault = view.peek(cl.vault);
                vault->at(sfAssetsAvailable) += credit;
                vault->at(sfAssetsTotal) += credit;
                view.update(vault);
                addUsd(view, cl, vault->at(sfAccount), credit);
            };
        };
        auto const liquidation =
            loanTx(ttLOAN_PAY, cl.liquidator.id(), cl, tfLoanLiquidate, cl.usd()(10).value());

        testcase(
            "Loan collateral invariant 9: AssetsAvailable rises one unit less than its claim "
            "falls");
        checkMutation(env, liquidation, vaultShort(1), {tesSUCCESS, tesSUCCESS}, std::nullopt);

        testcase(
            "Loan collateral invariant 9: AssetsAvailable rises two units less than its claim "
            "falls");
        expectInvariantFailure(
            env, liquidation, vaultShort(2), "recovery credit differs from the fall in its claim");

        testcase("Loan collateral invariant 9: AssetsAvailable rises more than its claim falls");
        expectInvariantFailure(
            env, liquidation, vaultShort(-1), "recovery credit differs from the fall in its claim");
    }

    void
    testCollateralMoveEntriesInvariant()
    {
        testcase("Loan collateral invariant 5: LoanBroker entries in a deposit");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const deposit =
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, tfLoanCollateralDeposit, XRP(1).value());

        // A LoanBroker modified without change passes.
        checkMutation(
            env,
            deposit,
            [&](ApplyView& view) {
                depositXrp(view, cl);
                touch(view, cl.broker);
            },
            {tesSUCCESS, tesSUCCESS},
            std::nullopt);

        expectInvariantFailure(
            env,
            deposit,
            [&](ApplyView& view) {
                depositXrp(view, cl);
                insertBroker(view, cl);
            },
            "collateral deposit or withdrawal changed a Vault or LoanBroker");
        expectInvariantFailure(
            env,
            deposit,
            [&](ApplyView& view) {
                depositXrp(view, cl);
                view.erase(view.peek(cl.broker));
            },
            "collateral deposit or withdrawal changed a Vault or LoanBroker");
    }

    void
    testLoanPaidOffBalancesInvariant()
    {
        testcase("Loan with zero payments remaining owes nothing");

        using namespace jtx;

        Env env(*this, all_);
        auto const cl = createCollateralLoan(env, false);
        auto const payment = loanTx(ttLOAN_PAY, cl.borrower.id(), cl, 0, cl.usd()(100).value());

        // Clears the Loan's payments and TotalValueOutstanding, leaving field at 1.
        auto const owing = [&cl](SF_NUMBER const& field) {
            return [&cl, f = &field](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfPaymentRemaining) = 0;
                loan->at(sfTotalValueOutstanding) = Number{};
                loan->at(sfPrincipalOutstanding) = Number{};
                loan->at(sfManagementFeeOutstanding) = Number{};
                loan->at(*f) = Number{1};
                view.update(loan);
            };
        };
        expectInvariantFailure(
            env,
            payment,
            owing(sfPrincipalOutstanding),
            "Loan with zero payments remaining has not been paid off");
        expectInvariantFailure(
            env,
            payment,
            owing(sfManagementFeeOutstanding),
            "Loan with zero payments remaining has not been paid off");
    }

    void
    testImpairedLoanPayUnderLendingV11()
    {
        testcase(
            "LoanPay liquidating an impaired loan passes the Loan invariants of "
            "LendingProtocolV1_1");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        auto const cl = createCollateralLoan(env, false);

        // A loan is impaired only once its payment is late; the liquidation clears it.
        env.close(std::chrono::seconds{700});
        env(loan::manage(cl.lender, cl.loan.key, tfLoanImpair));
        env.close();
        setXrpPrice(env, cl, 6, false);
        env(loan::pay(cl.liquidator, cl.loan.key, cl.usd()(100).value(), tfLoanLiquidate),
            Fee(env.current()->fees().base * 20));
        env.close();
        if (auto const loan = env.le(cl.loan); BEAST_EXPECT(loan))
            BEAST_EXPECT(!loan->isFlag(lsfLoanImpaired));
    }

    void
    testLoanPayZeroIntervalInvariant()
    {
        testcase("LoanPay must advance NextPaymentDueDate by a PaymentInterval above 0");

        using namespace jtx;

        Env env(*this, all_ | featureLendingProtocolV1_1);
        auto const cl = createCollateralLoan(env, false);

        expectInvariantFailure(
            env,
            loanTx(ttLOAN_PAY, cl.borrower.id(), cl, 0, cl.usd()(100).value()),
            [&](ApplyView& view) {
                auto const loan = view.peek(cl.loan);
                loan->at(sfPrincipalOutstanding) -= Number{1};
                loan->at(sfTotalValueOutstanding) -= Number{1};
                loan->at(sfPaymentRemaining) -= 1;
                loan->at(sfNextPaymentDueDate) += 600;
                loan->at(sfPaymentInterval) = 0;
                view.update(loan);
            },
            "loan pay must advance NextPaymentDueDate by a positive multiple of PaymentInterval");
    }

    // Tests run under each entry in amendmentCombinations().
    void
    runAmendmentSensitive(FeatureBitset features)
    {
        testLoanPayComputePeriodicPaymentInvariants(features);
        testLoanPayDebtDecreaseInvariant(features);
        testLoanPayOverpaymentScheduleInvariant(features);
        testAccountSendMptMinAmountInvariant(features);
        testMinimumBrokerCoverConsistency(features);
    }

public:
    void
    run() override
    {
        testLoanSetRecipientScaleInvariant();
        testLoanPayInterestDueNonNegativeInvariant();
        testCollateralBalanceInvariant();
        testCollateralBalanceInvariantVaultAsset();
        testCollateralCoverAboveBalanceInvariant();
        testCollateralCoverOneUnitAboveBalance();
        testCollateralLineMoveExact();
        testCollateralDefaultClaimsInvariant();
        testCollateralClaimIncreaseInvariant();
        testCollateralCoverClaimOrderInvariant();
        testCollateralMarginCallInvariant();
        testCollateralSeizureInvariant();
        testCollateralMoveBrokerInvariant();
        testCollateralMoveVaultInvariant();
        testCollateralRecoveryInvariant();
        testCollateralMovesUnderLendingV11();
        testCollateralSeizedMarginCall();
        testCollateralFieldRemovedInvariant();
        testBrokerZeroOwnerDirectoryInvariant();
        testLiquidationMissingLoanInvariant();
        testLiquidationDelegatedFeeInvariant();
        testLiquidationWithoutPriceInvariant();
        testLiquidationUnrepresentableBoundInvariant();
        testSelfLiquidationSettledInvariant();
        testSeizureAboveCreditInvariant();
        testSelfLiquidationAllSeizedInvariant();
        testSelfLiquidationDefaultRecoveredInvariant();
        testSelfLiquidationDefaultAllSeizedInvariant();
        testBrokerDeleteWithoutVaultInvariant();
        testBrokerNegativeTotalsInvariant();
        testCollateralBrokerDelete();
        testCollateralClearedClaimCreditInvariant();
        testCollateralMarginCallStateInvariant();
        testCollateralDefaultWithoutBrokerInvariant();
        testCollateralDefaultVaultAssetInvariant();
        testCollateralDepositDefaultedInvariant();
        testCollateralRecoveryCreatedBrokerInvariant();
        testCollateralLiquidationWithoutBrokerInvariant();
        testCollateralCoverCreditInvariant();
        testCollateralVaultCreditInvariant();
        testCollateralMoveEntriesInvariant();
        testLoanPaidOffBalancesInvariant();
        testImpairedLoanPayUnderLendingV11();
        testLoanPayZeroIntervalInvariant();
        for (auto const& features : jtx::amendmentCombinations(
                 {fixCleanup3_1_3, fixCleanup3_2_0, featureMPTokensV2}, all_))
            runAmendmentSensitive(features);
    }
};

BEAST_DEFINE_TESTSUITE(LoanInvariants, tx, xrpl);

}  // namespace xrpl::test
