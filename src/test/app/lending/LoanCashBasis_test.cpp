#include <test/app/lending/LoanTestBase.h>
#include <test/app/vault/VaultFixAfterCreate.h>
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/permissioned_domains.h>
#include <test/jtx/ter.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/ledger/helpers/VaultHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <tuple>

namespace xrpl::test {

// LendingProtocolV1_1 ("cash-basis" accounting) dedicated coverage.
//
// Existing tests never enable featureLendingProtocolV1_1 (see `all_`
// above), so these are the only tests in this file that exercise the
// amendment. They are called once, directly, from
// runAmendmentIndependent() -- not looped through
// runAmendmentSensitive()/amendmentCombinations(), since doing so would
// require re-deriving instant-recognition-specific expected values for ~15
// unrelated regression tests.
class LoanCashBasis_test : public LoanTestBase
{
private:
    // These tests are about CashBasis Vaults and their Legacy counterparts, so each Env starts with
    // withoutFixedPrecision(features) (VaultFixAfterCreate.h) and this enables
    // fixLendingProtocolV1_2 once the Vault exists.
    BrokerInfo
    createVaultAndBrokerBeforeFix(
        jtx::Env& env,
        FeatureBitset const& features,
        jtx::PrettyAsset const& asset,
        jtx::Account const& lender,
        BrokerParameters const& params)
    {
        BrokerInfo broker{createVaultAndBroker(env, asset, lender, params)};
        if (auto const vault = env.le(broker.vaultKeylet()); BEAST_EXPECT(vault))
        {
            BEAST_EXPECT(
                getVaultVersion(vault) ==
                (features[featureLendingProtocolV1_1] ? VaultVersion::CashBasis
                                                      : VaultVersion::Legacy));
        }
        enableFixAfterCreate(*this, env, features, broker.vaultKeylet());
        return broker;
    }

    // 1. LoanSet origination: Vault.AssetsTotal/LoanBroker.DebtTotal deltas,
    // and the AssetsMaximum/DebtMaximum guards. Instant-recognition AssetsMaximum still
    // requires headroom for interestDue; cash-basis AssetsMaximum does not,
    // because origination does not credit interest into AssetsTotal.
    void
    testCashBasisLoanSetOrigination()
    {
        testcase("cash-basis: LoanSet origination");

        using namespace jtx;
        using namespace loan;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 100'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };

        Number const principalRequest{10'000};
        TenthBips32 const interestRate{percentageToTenthBips(10)};
        std::uint32_t const paymentTotal = 2;
        std::uint32_t const paymentInterval = 86400;

        // Creates a broker/vault, submits a single LoanSet with a nonzero
        // interest rate, and returns the observed Vault.AssetsTotal /
        // LoanBroker.DebtTotal deltas plus the loan's own computed
        // interestDue and principalOutstanding.
        auto const runOrigination = [&](FeatureBitset features) {
            Env env(*this, withoutFixedPrecision(features));

            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(1'000'000), lender, borrower);
            env.close();

            BrokerInfo const broker =
                createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

            auto const vaultBefore = env.le(broker.vaultKeylet());
            auto const brokerBefore = env.le(broker.brokerKeylet());
            BEAST_EXPECT(vaultBefore && brokerBefore);
            Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
            Number const debtTotalBefore = brokerBefore->at(sfDebtTotal);

            auto const loanSequence = brokerBefore->at(sfLoanSequence);
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

            env(set(borrower, broker.brokerID, xrpAsset(principalRequest).value()),
                kCounterparty(lender),
                kInterestRate(interestRate),
                kPaymentTotal(paymentTotal),
                kPaymentInterval(paymentInterval),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(tesSUCCESS));
            env.close();

            auto const loanSle = env.le(loanKeylet);
            BEAST_EXPECT(loanSle);
            Number const principalOutstanding = loanSle->at(sfPrincipalOutstanding);
            Number const totalValueOutstanding = loanSle->at(sfTotalValueOutstanding);
            Number const interestDue = totalValueOutstanding - principalOutstanding;
            BEAST_EXPECT(interestDue > beast::kZero);
            BEAST_EXPECT(principalOutstanding == xrpAsset(principalRequest).value());

            auto const vaultAfter = env.le(broker.vaultKeylet());
            auto const brokerAfter = env.le(broker.brokerKeylet());
            BEAST_EXPECT(vaultAfter && brokerAfter);
            Number const assetsTotalDelta =
                Number(vaultAfter->at(sfAssetsTotal)) - assetsTotalBefore;
            Number const debtTotalDelta = Number(brokerAfter->at(sfDebtTotal)) - debtTotalBefore;

            return std::make_tuple(
                assetsTotalDelta, debtTotalDelta, interestDue, principalOutstanding);
        };

        Number interestDueCash{};
        Number principalOutstandingCash{};
        {
            auto const [assetsTotalDelta, debtTotalDelta, interestDue, principalOutstanding] =
                runOrigination(all_ | featureLendingProtocolV1_1);
            interestDueCash = interestDue;
            principalOutstandingCash = principalOutstanding;

            BEAST_EXPECTS(
                assetsTotalDelta == beast::kZero,
                "cash-basis origination must not change AssetsTotal; delta=" +
                    to_string(assetsTotalDelta));
            BEAST_EXPECTS(
                debtTotalDelta == principalOutstanding,
                "cash-basis origination must add principal-only to DebtTotal; delta=" +
                    to_string(debtTotalDelta) + " principal=" + to_string(principalOutstanding));
        }

        {
            auto const [assetsTotalDelta, debtTotalDelta, interestDue, principalOutstanding] =
                runOrigination(all_);

            BEAST_EXPECTS(
                assetsTotalDelta == interestDue,
                "instant-recognition origination must add interestDue to AssetsTotal; delta=" +
                    to_string(assetsTotalDelta) + " interestDue=" + to_string(interestDue));
            BEAST_EXPECTS(
                debtTotalDelta == principalOutstanding + interestDue,
                "instant-recognition origination must add principal+interest to DebtTotal; delta=" +
                    to_string(debtTotalDelta));
        }

        // AssetsMaximum guard checks interestDue headroom only under
        // instant interest recognition; DebtMaximum guard also varies by model.
        auto const runVaultGuard = [&](FeatureBitset features, Number const& slack, TER expected) {
            Env env(*this, withoutFixedPrecision(features));

            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(1'000'000), lender, borrower);
            env.close();

            BrokerInfo const broker =
                createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

            auto const vaultSle = env.le(broker.vaultKeylet());
            BEAST_EXPECT(vaultSle);
            Number const assetsTotalBefore = vaultSle->at(sfAssetsTotal);

            Vault const vault{env};
            auto tx = vault.set({.owner = lender, .id = broker.vaultID});
            tx[sfAssetsMaximum] = assetsTotalBefore + slack;
            env(tx);
            env.close();

            env(set(borrower, broker.brokerID, xrpAsset(principalRequest).value()),
                kCounterparty(lender),
                kInterestRate(interestRate),
                kPaymentTotal(paymentTotal),
                kPaymentInterval(paymentInterval),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(expected));
            env.close();
        };

        auto const runBrokerGuard =
            [&](FeatureBitset features, Number const& debtMaximum, TER expected) {
                Env env(*this, withoutFixedPrecision(features));

                Account const lender{"lender"};
                Account const borrower{"borrower"};
                env.fund(XRP(1'000'000), lender, borrower);
                env.close();

                BrokerInfo const broker =
                    createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

                env(loan_broker::set(lender, broker.vaultID),
                    loan_broker::kLoanBrokerId(broker.brokerID),
                    loan_broker::kDebtMaximum(debtMaximum),
                    Fee(env.current()->fees().base * 2));
                env.close();

                env(set(borrower, broker.brokerID, xrpAsset(principalRequest).value()),
                    kCounterparty(lender),
                    kInterestRate(interestRate),
                    kPaymentTotal(paymentTotal),
                    kPaymentInterval(paymentInterval),
                    Sig(sfCounterpartySignature, lender),
                    Fee(env.current()->fees().base * 2),
                    Ter(expected));
                env.close();
            };

        Number const oneDrop = xrpAsset(1).value();
        {
            testcase(
                "instant-recognition: LoanSet AssetsMaximum guard checks interestDue headroom");
            // Guard rejects when there's not quite enough headroom for the
            // interest.
            runVaultGuard(all_, interestDueCash - oneDrop, tecLIMIT_EXCEEDED);
            // Guard accepts at the exact boundary.
            runVaultGuard(all_, interestDueCash, tesSUCCESS);
        }

        {
            testcase("cash-basis: LoanSet AssetsMaximum guard ignores interestDue headroom");
            // Even far less headroom than interestDue still succeeds, since
            // cash-basis origination never adds interest to AssetsTotal.
            runVaultGuard(all_ | featureLendingProtocolV1_1, oneDrop, tesSUCCESS);
            // Fully subscribed: AssetsTotal == AssetsMaximum. Instant-recognition preclaim
            // used to refuse this; origination must still succeed because it
            // does not change AssetsTotal.
            runVaultGuard(all_ | featureLendingProtocolV1_1, Number{0}, tesSUCCESS);
        }

        // DebtMaximum guard: cash-basis projects principal-only DebtTotal;
        // instant recognition projects principal + interestDue.
        for (auto const cashBasis : {true, false})
        {
            testcase(
                std::string("LoanSet DebtMaximum guard (") +
                (cashBasis ? "cash-basis)" : "instant-recognition)"));
            auto const features = cashBasis ? all_ | featureLendingProtocolV1_1 : all_;
            Number const newDebtTotal =
                principalOutstandingCash + (cashBasis ? Number{} : interestDueCash);
            runBrokerGuard(features, newDebtTotal - oneDrop, tecLIMIT_EXCEEDED);
            runBrokerGuard(features, newDebtTotal, tesSUCCESS);
        }
    }

    // 2. LoanPay: regular, late, overpayment, and full-payment types.
    // Assert Vault.AssetsTotal/LoanBroker.DebtTotal deltas match
    // interestPaid/principalPaid under cash-basis, and cross-check the
    // amendment-disabled run's deltas against the documented instant-recognition
    // formula (AssetsTotal += valueChange; DebtTotal mirrors the loan's own
    // TotalValueOutstanding delta exactly, since instant-recognition debt recognition
    // tracks total loan value).
    void
    testCashBasisLoanPay()
    {
        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;
        using Tp = NetClock::time_point;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };

        Number const principalRequest{12'000};
        TenthBips32 const interestRate{percentageToTenthBips(12)};
        std::uint32_t const paymentTotal = 4;
        std::uint32_t const paymentInterval = 600;
        std::uint32_t const gracePeriod = 300;

        struct PaymentDeltas
        {
            Number principalPaid;
            Number assetsTotalDelta;
            Number debtTotalDelta;
            Number totalValueDelta;
        };

        // Sets up a fresh broker + loan, advances time, submits a single
        // payment of the given type/amount, and returns the observed deltas.
        auto const runPayment =
            [&](FeatureBitset features,
                std::uint32_t loanSetFlags,
                std::uint32_t payFlags,
                std::function<void(Env&, Tp const&)> const& advanceTime,
                std::function<STAmount(LoanState const&)> const& paymentAmount) {
                Env env(*this, withoutFixedPrecision(features));

                Account const lender{"lender"};
                Account const borrower{"borrower"};
                env.fund(XRP(10'000'000), lender, borrower);
                env.close();

                BrokerInfo const broker =
                    createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

                LoanParameters const loanParams{
                    .account = borrower,
                    .counter = lender,
                    .principalRequest = principalRequest,
                    .interest = interestRate,
                    .payTotal = paymentTotal,
                    .payInterval = paymentInterval,
                    .gracePd = gracePeriod,
                    .flags = loanSetFlags,
                };

                auto const brokerBeforeLoan = env.le(broker.brokerKeylet());
                BEAST_EXPECT(brokerBeforeLoan);
                auto const loanSequence = brokerBeforeLoan->at(sfLoanSequence);
                auto const loanKeylet =
                    keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

                env(loanParams(env, broker));
                env.close();

                LoanState const state = getCurrentState(env, broker, loanKeylet);

                advanceTime(env, state.startDate);

                auto const vaultBefore = env.le(broker.vaultKeylet());
                auto const brokerBefore = env.le(broker.brokerKeylet());
                auto const loanBefore = env.le(loanKeylet);
                BEAST_EXPECT(vaultBefore && brokerBefore && loanBefore);

                Number const principalBefore = loanBefore->at(sfPrincipalOutstanding);
                Number const totalValueBefore = loanBefore->at(sfTotalValueOutstanding);
                Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
                Number const debtTotalBefore = brokerBefore->at(sfDebtTotal);

                STAmount const amount = paymentAmount(state);
                env(pay(borrower, loanKeylet.key, amount, payFlags), Ter(tesSUCCESS));
                env.close();

                auto const vaultAfter = env.le(broker.vaultKeylet());
                auto const brokerAfter = env.le(broker.brokerKeylet());
                auto const loanAfter = env.le(loanKeylet);
                BEAST_EXPECT(vaultAfter && brokerAfter && loanAfter);

                Number const principalAfter = loanAfter->at(sfPrincipalOutstanding);
                Number const totalValueAfter = loanAfter->at(sfTotalValueOutstanding);
                Number const assetsTotalAfter = vaultAfter->at(sfAssetsTotal);
                Number const debtTotalAfter = brokerAfter->at(sfDebtTotal);

                return PaymentDeltas{
                    .principalPaid = principalBefore - principalAfter,
                    .assetsTotalDelta = assetsTotalAfter - assetsTotalBefore,
                    .debtTotalDelta = debtTotalAfter - debtTotalBefore,
                    .totalValueDelta = totalValueAfter - totalValueBefore,
                };
            };

        // Compares the disabled (instant-recognition) and enabled (cash-basis) runs
        // of the same payment scenario, and asserts the documented
        // relationships between them.
        auto const checkScenario = [&](std::string const& label,
                                       PaymentDeltas const& off,
                                       PaymentDeltas const& on) {
            testcase("cash-basis: LoanPay " + label);

            // The loan's own PrincipalOutstanding field is untouched by
            // the amendment.
            BEAST_EXPECTS(
                off.principalPaid == on.principalPaid,
                "principalPaid must be amendment-independent; off=" + to_string(off.principalPaid) +
                    " on=" + to_string(on.principalPaid));

            // Whole-life structural invariant: DebtTotal (which
            // recognizes a loan's full remaining value as debt) must
            // change exactly as the loan's own TotalValueOutstanding
            // does.
            BEAST_EXPECTS(
                off.debtTotalDelta == off.totalValueDelta,
                "instant-recognition DebtTotal delta must mirror TotalValueOutstanding delta; "
                "debtTotalDelta=" +
                    to_string(off.debtTotalDelta) +
                    " totalValueDelta=" + to_string(off.totalValueDelta));

            // Derive interestPaid from the instant-recognition run's independent
            // ledger deltas:
            //   assetsTotalDelta_off == valueChange
            //   debtTotalDelta_off == valueChange - (principalPaid + interestPaid)
            // => interestPaid == assetsTotalDelta_off - debtTotalDelta_off - principalPaid
            Number const interestPaid =
                off.assetsTotalDelta - off.debtTotalDelta - off.principalPaid;
            BEAST_EXPECTS(
                interestPaid >= beast::kZero,
                "derived interestPaid must be non-negative: " + to_string(interestPaid));

            BEAST_EXPECTS(
                on.assetsTotalDelta == interestPaid,
                "cash-basis AssetsTotal delta must equal interestPaid; delta=" +
                    to_string(on.assetsTotalDelta) + " interestPaid=" + to_string(interestPaid));
            BEAST_EXPECTS(
                on.debtTotalDelta == -on.principalPaid,
                "cash-basis DebtTotal delta must equal -principalPaid; delta=" +
                    to_string(on.debtTotalDelta) + " principalPaid=" + to_string(on.principalPaid));
        };

        // ---- Regular, on-time payment ----
        {
            auto const noAdvance = [](Env& env, Tp const&) { env.close(); };
            auto const regularAmount = [&](LoanState const& state) {
                return STAmount{
                    xrpAsset,
                    roundPeriodicPayment(xrpAsset, state.periodicPayment, state.loanScale) *
                        Number{3, -1} * 5};  // 1.5x, so only a single period is paid
            };

            auto const off = runPayment(all_, 0, 0, noAdvance, regularAmount);
            auto const on =
                runPayment(all_ | featureLendingProtocolV1_1, 0, 0, noAdvance, regularAmount);

            // Regular, on-time payments never change the loan's value beyond
            // normal amortization (production asserts valueChange == 0), so
            // AssetsTotal must be unaffected in the instant-recognition run.
            BEAST_EXPECTS(
                off.assetsTotalDelta == beast::kZero,
                "regular on-time payment must not change AssetsTotal under instant recognition; "
                "delta=" +
                    to_string(off.assetsTotalDelta));

            checkScenario("regular payment", off, on);
        }

        // ---- Late payment ----
        {
            auto const advancePastDue = [&](Env& env, Tp const& startDate) {
                env.close(startDate + std::chrono::seconds(paymentInterval + 1));
            };
            auto const lateAmount = [&](LoanState const& state) {
                return STAmount{
                    xrpAsset,
                    roundPeriodicPayment(xrpAsset, state.periodicPayment, state.loanScale) *
                        Number{3}};  // generous; excess is not withdrawn
            };

            auto const off = runPayment(all_, 0, tfLoanLatePayment, advancePastDue, lateAmount);
            auto const on = runPayment(
                all_ | featureLendingProtocolV1_1,
                0,
                tfLoanLatePayment,
                advancePastDue,
                lateAmount);

            checkScenario("late payment", off, on);
        }

        // ---- Overpayment ----
        {
            auto const noAdvance = [](Env& env, Tp const&) { env.close(); };
            auto const overpayAmount = [&](LoanState const& state) {
                // One regular period, plus a generous extra principal
                // paydown.
                return STAmount{
                    xrpAsset,
                    roundPeriodicPayment(xrpAsset, state.periodicPayment, state.loanScale) +
                        xrpAsset(2'000).value()};
            };

            auto const off =
                runPayment(all_, tfLoanOverpayment, tfLoanOverpayment, noAdvance, overpayAmount);
            auto const on = runPayment(
                all_ | featureLendingProtocolV1_1,
                tfLoanOverpayment,
                tfLoanOverpayment,
                noAdvance,
                overpayAmount);

            checkScenario("overpayment", off, on);
        }

        // ---- Full payment ----
        {
            auto const noAdvance = [](Env& env, Tp const&) { env.close(); };
            auto const fullAmount = [&](LoanState const&) {
                // Generously large: full payment only ever consumes exactly
                // what's due (principal + accrued interest; close fee/
                // prepayment penalty are 0 here), excess is not withdrawn.
                return STAmount{xrpAsset, xrpAsset(principalRequest).value() * Number{2}};
            };

            auto const off = runPayment(all_, 0, tfLoanFullPayment, noAdvance, fullAmount);
            auto const on = runPayment(
                all_ | featureLendingProtocolV1_1, 0, tfLoanFullPayment, noAdvance, fullAmount);

            checkScenario("full payment", off, on);
        }
    }

    // VaultSet must still succeed when cash-basis LoanPay has already pushed
    // AssetsTotal above a nonzero AssetsMaximum. Before fixCleanup3_4_0,
    // ValidVault rejects that with tecINVARIANT_FAILED even though
    // VaultSet::doApply and the product rule allow the over-cap state when
    // the excess is interest.
    void
    testVaultSetWhileAssetsTotalExceedsMaximum()
    {
        using namespace jtx;
        using namespace loan;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };

        auto const run =
            [&](FeatureBitset features, TER expectedOverCapSet, bool native, bool vaultPrivate) {
                bool const fix340Enabled = features[fixCleanup3_4_0];
                testcase(
                    std::string("cash-basis: VaultSet while AssetsTotal exceeds AssetsMaximum") +
                    (native ? " XRP" : " IOU") + (vaultPrivate ? " private" : "") +
                    (fix340Enabled ? " (fixCleanup3_4_0)" : " (pre-fix)"));

                Account const issuer{"issuer"};
                Account const lender{"lender"};
                Account const borrower{"borrower"};
                Env env(*this, withoutFixedPrecision(features));

                BrokerParameters params = brokerParams;
                if (vaultPrivate)
                    params.vaultFlags = tfVaultPrivate;

                PrettyAsset vaultAsset = xrpAsset;
                if (native)
                {
                    env.fund(XRP(10'000'000), lender, borrower);
                    env.close();
                }
                else
                {
                    vaultAsset = createFundedIouAsset(env, issuer, lender, borrower);
                }

                BrokerInfo const broker =
                    createVaultAndBrokerBeforeFix(env, features, vaultAsset, lender, params);
                auto const vaultBefore = env.le(broker.vaultKeylet());
                BEAST_EXPECT(vaultBefore);
                // One unit at the vault's asset scale so the stored cap is
                // strictly above AssetsTotal (a smaller ULP rounds away).
                // Cash-basis origination does not credit interest, so LoanSet
                // still succeeds.
                Number const slack{1, -static_cast<int>(vaultBefore->at(sfScale))};
                Number const assetsMaximum = Number(vaultBefore->at(sfAssetsTotal)) + slack;

                Vault const vault{env};
                {
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfAssetsMaximum] = assetsMaximum;
                    env(tx);
                    env.close();
                }

                {
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfData] = "AA";
                    env(tx, Ter(tesSUCCESS));
                    env.close();
                }

                auto const brokerBeforeLoan = env.le(broker.brokerKeylet());
                BEAST_EXPECT(brokerBeforeLoan);
                auto const loanKeylet = keylet::loan(
                    broker.brokerID, SeqProxy::rawSequence(brokerBeforeLoan->at(sfLoanSequence)));

                LoanParameters const loanParams{
                    .account = borrower,
                    .counter = lender,
                    .principalRequest = 12'000,
                    .interest = TenthBips32{percentageToTenthBips(12)},
                    .payTotal = 4,
                    .payInterval = 600,
                    .gracePd = 300,
                };
                env(loanParams(env, broker));
                env.close();

                auto const vaultAfterLoan = env.le(broker.vaultKeylet());
                BEAST_EXPECT(vaultAfterLoan);
                BEAST_EXPECT(vaultAfterLoan->at(sfAssetsTotal) <= assetsMaximum);

                LoanState const state = getCurrentState(env, broker, loanKeylet);
                STAmount const payment{
                    vaultAsset,
                    roundPeriodicPayment(vaultAsset, state.periodicPayment, state.loanScale) *
                        Number{3, -1} * 5};
                env(pay(borrower, loanKeylet.key, payment), Ter(tesSUCCESS));
                env.close();

                auto const vaultAboveMaximum = env.le(broker.vaultKeylet());
                BEAST_EXPECT(vaultAboveMaximum);
                BEAST_EXPECT(vaultAboveMaximum->at(sfAssetsTotal) > assetsMaximum);
                BEAST_EXPECT(vaultAboveMaximum->at(sfAssetsMaximum) == assetsMaximum);

                {
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfData] = "BB";
                    env(tx, Ter(expectedOverCapSet));
                    env.close();
                }

                if (vaultPrivate)
                {
                    pdomain::Credentials const credentials{
                        {.issuer = lender, .credType = "credential"},
                    };
                    env(pdomain::setTx(lender, credentials));
                    auto const domainId = pdomain::getNewDomain(env.meta());
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfDomainID] = to_string(domainId);
                    env(tx, Ter(expectedOverCapSet));
                    env.close();
                }

                if (!fix340Enabled)
                    return;

                {
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfAssetsMaximum] = assetsMaximum;
                    env(tx, Ter(tecLIMIT_EXCEEDED));
                    env.close();
                }

                {
                    auto tx = vault.set({.owner = lender, .id = broker.vaultID});
                    tx[sfAssetsMaximum] = Number{0};
                    env(tx, Ter(tesSUCCESS));
                    env.close();
                }
            };

        FeatureBitset const withFix = all_ | featureLendingProtocolV1_1;
        FeatureBitset const withoutFix = withFix - fixCleanup3_4_0;

        run(withFix, tesSUCCESS, true, true);
        run(withoutFix, tecINVARIANT_FAILED, true, true);
        run(withFix, tesSUCCESS, false, false);
        run(withoutFix, tecINVARIANT_FAILED, false, false);
    }

    void
    testCashBasisLoanSetAfterInterestExceedsCap()
    {
        testcase("cash-basis: LoanSet after interest pushes AssetsTotal past AssetsMaximum");

        using namespace jtx;
        using namespace loan;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
        };

        Account const lender{"lender"};
        Account const borrower{"borrower"};
        FeatureBitset const features{all_ | featureLendingProtocolV1_1};
        Env env(*this, withoutFixedPrecision(features));
        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        BrokerInfo const broker =
            createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);
        auto const vaultBefore = env.le(broker.vaultKeylet());
        BEAST_EXPECT(vaultBefore);
        Number const assetsMaximum = Number(vaultBefore->at(sfAssetsTotal));

        Vault const vault{env};
        {
            auto tx = vault.set({.owner = lender, .id = broker.vaultID});
            tx[sfAssetsMaximum] = assetsMaximum;
            env(tx);
            env.close();
        }

        auto const brokerBeforeLoan = env.le(broker.brokerKeylet());
        BEAST_EXPECT(brokerBeforeLoan);
        auto const firstLoanKeylet = keylet::loan(
            broker.brokerID, SeqProxy::rawSequence(brokerBeforeLoan->at(sfLoanSequence)));

        Number const firstPrincipal = xrpAsset(12'000).value();
        env(set(borrower, broker.brokerID, firstPrincipal),
            kCounterparty(lender),
            kInterestRate(TenthBips32{percentageToTenthBips(12)}),
            kPaymentTotal(4),
            kPaymentInterval(600),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultAfterFirst = env.le(broker.vaultKeylet());
        BEAST_EXPECT(vaultAfterFirst);
        BEAST_EXPECT(vaultAfterFirst->at(sfAssetsTotal) == assetsMaximum);
        BEAST_EXPECT(vaultAfterFirst->at(sfAssetsAvailable) == assetsMaximum - firstPrincipal);

        LoanState const state = getCurrentState(env, broker, firstLoanKeylet);
        STAmount const payment{
            xrpAsset,
            roundPeriodicPayment(xrpAsset, state.periodicPayment, state.loanScale) * Number{3, -1} *
                5};
        env(pay(borrower, firstLoanKeylet.key, payment), Ter(tesSUCCESS));
        env.close();

        auto const vaultAfterPay = env.le(broker.vaultKeylet());
        BEAST_EXPECT(vaultAfterPay);
        BEAST_EXPECT(vaultAfterPay->at(sfAssetsTotal) > assetsMaximum);
        BEAST_EXPECT(vaultAfterPay->at(sfAssetsAvailable) > beast::kZero);

        auto const brokerAfterPay = env.le(broker.brokerKeylet());
        BEAST_EXPECT(brokerAfterPay);
        auto const secondLoanKeylet = keylet::loan(
            broker.brokerID, SeqProxy::rawSequence(brokerAfterPay->at(sfLoanSequence)));

        Number const secondPrincipal = xrpAsset(1'000).value();
        env(set(borrower, broker.brokerID, secondPrincipal),
            kCounterparty(lender),
            kInterestRate(TenthBips32{percentageToTenthBips(12)}),
            kPaymentTotal(4),
            kPaymentInterval(600),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2),
            Ter(tesSUCCESS));
        env.close();

        auto const vaultAfterSecond = env.le(broker.vaultKeylet());
        auto const secondLoan = env.le(secondLoanKeylet);
        BEAST_EXPECT(vaultAfterSecond && secondLoan);
        BEAST_EXPECT(vaultAfterSecond->at(sfAssetsTotal) == vaultAfterPay->at(sfAssetsTotal));
        BEAST_EXPECT(secondLoan->at(sfPrincipalOutstanding) == secondPrincipal);
    }

    // 3. LoanManage: impair and default.
    void
    testCashBasisLoanManage()
    {
        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{percentageToTenthBips(10)},
            .coverDeposit = 5'000,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{percentageToTenthBips(25)},
        };

        Number const principalRequest{10'000};
        TenthBips32 const interestRate{percentageToTenthBips(12)};
        std::uint32_t const paymentTotal = 4;
        std::uint32_t const paymentInterval = 600;
        std::uint32_t const gracePeriod = 60;

        auto setupLoan = [&](Env& env, FeatureBitset const& features) {
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(10'000'000), lender, borrower);
            env.close();

            BrokerInfo const broker =
                createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

            LoanParameters const loanParams{
                .account = borrower,
                .counter = lender,
                .principalRequest = principalRequest,
                .interest = interestRate,
                .payTotal = paymentTotal,
                .payInterval = paymentInterval,
                .gracePd = gracePeriod,
            };

            auto const brokerBeforeLoan = env.le(broker.brokerKeylet());
            BEAST_EXPECT(brokerBeforeLoan);
            auto const loanSequence = brokerBeforeLoan->at(sfLoanSequence);
            auto const loanKeylet =
                keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

            env(loanParams(env, broker));
            env.close();

            return std::make_tuple(broker, loanKeylet, lender, borrower);
        };

        // ---- impair, then default ----
        auto const runDefault = [&](FeatureBitset features) {
            Env env(*this, withoutFixedPrecision(features));
            auto const [broker, loanKeylet, lender, borrower] = setupLoan(env, features);

            auto const loanBeforeImpair = env.le(loanKeylet);
            BEAST_EXPECT(loanBeforeImpair);
            Number const principalOutstanding = loanBeforeImpair->at(sfPrincipalOutstanding);
            Number const totalValueOutstanding = loanBeforeImpair->at(sfTotalValueOutstanding);
            Number const managementFeeOutstanding =
                loanBeforeImpair->at(sfManagementFeeOutstanding);

            Number const expectedExposure =
                env.current()->rules().enabled(featureLendingProtocolV1_1)
                ? principalOutstanding
                : totalValueOutstanding - managementFeeOutstanding;

            advancePastDueDate(env, loanKeylet);
            env(manage(lender, loanKeylet.key, tfLoanImpair), Ter(tesSUCCESS));
            env.close();

            LoanState const state = getCurrentState(env, broker, loanKeylet);
            env.close(
                state.startDate + std::chrono::seconds(paymentInterval) +
                std::chrono::seconds(gracePeriod) + 60s);

            auto const vaultBefore = env.le(broker.vaultKeylet());
            auto const brokerBefore = env.le(broker.brokerKeylet());
            BEAST_EXPECT(vaultBefore && brokerBefore);
            Number const assetsTotalBefore = vaultBefore->at(sfAssetsTotal);
            Number const debtTotalBefore = brokerBefore->at(sfDebtTotal);
            Number const lossBefore = vaultBefore->at(sfLossUnrealized);
            Number const coverAvailableBefore = brokerBefore->at(sfCoverAvailable);

            env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
            env.close();

            auto const vaultAfter = env.le(broker.vaultKeylet());
            auto const brokerAfter = env.le(broker.brokerKeylet());
            BEAST_EXPECT(vaultAfter && brokerAfter);
            Number const assetsTotalDelta =
                Number(vaultAfter->at(sfAssetsTotal)) - assetsTotalBefore;
            Number const debtTotalDelta = Number(brokerAfter->at(sfDebtTotal)) - debtTotalBefore;
            Number const lossDelta = Number(vaultAfter->at(sfLossUnrealized)) - lossBefore;
            Number const coverAvailableDelta =
                Number(brokerAfter->at(sfCoverAvailable)) - coverAvailableBefore;

            Number const defaultCovered = -coverAvailableDelta;
            Number const vaultDefaultAmount = expectedExposure - defaultCovered;

            return std::make_tuple(
                expectedExposure, assetsTotalDelta, debtTotalDelta, lossDelta, vaultDefaultAmount);
        };

        for (auto const features : {all_ | featureLendingProtocolV1_1, all_})
        {
            testcase(
                std::string("cash-basis: LoanManage default (") +
                (features[featureLendingProtocolV1_1] ? "enabled)" : "disabled)"));
            auto const
                [expectedExposure,
                 assetsTotalDelta,
                 debtTotalDelta,
                 lossDelta,
                 vaultDefaultAmount] = runDefault(features);

            BEAST_EXPECTS(
                debtTotalDelta == -expectedExposure,
                "default must reduce DebtTotal by the unified default amount; delta=" +
                    to_string(debtTotalDelta) + " expected=" + to_string(expectedExposure));
            BEAST_EXPECTS(
                lossDelta == -expectedExposure,
                "default must reverse the earlier impair's LossUnrealized exactly; delta=" +
                    to_string(lossDelta) + " expected=" + to_string(expectedExposure));
            BEAST_EXPECTS(
                assetsTotalDelta == -vaultDefaultAmount,
                "default must reduce AssetsTotal by (defaultAmount - defaultCovered); delta=" +
                    to_string(assetsTotalDelta) + " expected=" + to_string(-vaultDefaultAmount));
        }
    }

    // 3b. LEVersion regression: a Vault created before featureLendingProtocolV1_1
    // activates (LEVersion absent) must keep instant interest recognition
    // forever, even after the amendment is later enabled -- the switch is
    // per-Vault (LEVersion == VaultVersion::CashBasis), not a single global amendment
    // flag.
    void
    testLegacyVaultKeepsInstantRecognitionAfterAmendmentEnabled()
    {
        testcase(
            "LEVersion: legacy vault keeps instant interest recognition after amendment enabled");

        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 1'000'000,
            .debtMax = 0,
            .coverRateMin = TenthBips32{percentageToTenthBips(10)},
            .coverDeposit = 5'000,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{percentageToTenthBips(25)},
        };

        Number const principalRequest{10'000};
        TenthBips32 const interestRate{percentageToTenthBips(12)};
        std::uint32_t const paymentTotal = 4;
        std::uint32_t const paymentInterval = 600;
        std::uint32_t const gracePeriod = 60;

        // Amendment disabled at Vault creation time: LEVersion stays absent.
        Env env(*this, all_);

        Account const lender{"lender"};
        Account const borrower{"borrower"};
        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        BrokerInfo const broker{createVaultAndBroker(env, xrpAsset, lender, brokerParams)};

        {
            auto const vaultSle = env.le(broker.vaultKeylet());
            BEAST_EXPECT(vaultSle);
            BEAST_EXPECT(!vaultSle->isFieldPresent(sfLEVersion));
        }

        // Now enable the amendment -- production dispatch must still treat
        // this specific Vault as instant interest recognition, since its LEVersion is
        // (and remains) absent.
        env.enableFeature(featureLendingProtocolV1_1);
        env.close();

        LoanParameters const loanParams{
            .account = borrower,
            .counter = lender,
            .principalRequest = principalRequest,
            .interest = interestRate,
            .payTotal = paymentTotal,
            .payInterval = paymentInterval,
            .gracePd = gracePeriod,
        };

        auto const brokerBeforeLoan = env.le(broker.brokerKeylet());
        BEAST_EXPECT(brokerBeforeLoan);
        auto const loanSequence = brokerBeforeLoan->at(sfLoanSequence);
        auto const loanKeylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

        // ---- LoanSet origination: instant-recognition formulas expected ----
        auto const vaultBeforeSet = env.le(broker.vaultKeylet());
        auto const brokerBeforeSet = env.le(broker.brokerKeylet());
        BEAST_EXPECT(vaultBeforeSet && brokerBeforeSet);
        Number const assetsTotalBeforeSet = vaultBeforeSet->at(sfAssetsTotal);
        Number const debtTotalBeforeSet = brokerBeforeSet->at(sfDebtTotal);

        env(loanParams(env, broker));
        env.close();

        auto const loanAfterSet = env.le(loanKeylet);
        BEAST_EXPECT(loanAfterSet);
        Number const principalOutstanding = loanAfterSet->at(sfPrincipalOutstanding);
        Number const totalValueOutstanding = loanAfterSet->at(sfTotalValueOutstanding);
        Number const interestDue = totalValueOutstanding - principalOutstanding;
        BEAST_EXPECT(interestDue > beast::kZero);

        auto const vaultAfterSet = env.le(broker.vaultKeylet());
        auto const brokerAfterSet = env.le(broker.brokerKeylet());
        BEAST_EXPECT(vaultAfterSet && brokerAfterSet);
        Number const assetsTotalDeltaSet =
            Number(vaultAfterSet->at(sfAssetsTotal)) - assetsTotalBeforeSet;
        Number const debtTotalDeltaSet =
            Number(brokerAfterSet->at(sfDebtTotal)) - debtTotalBeforeSet;

        BEAST_EXPECTS(
            assetsTotalDeltaSet == interestDue,
            "legacy vault origination must still add interestDue to AssetsTotal; delta=" +
                to_string(assetsTotalDeltaSet) + " interestDue=" + to_string(interestDue));
        BEAST_EXPECTS(
            debtTotalDeltaSet == principalOutstanding + interestDue,
            "legacy vault origination must still add principal+interest to DebtTotal; delta=" +
                to_string(debtTotalDeltaSet));

        LoanState const state = getCurrentState(env, broker, loanKeylet);
        env.close();

        // ---- LoanPay: instant-recognition formulas expected ----
        auto const vaultBeforePay = env.le(broker.vaultKeylet());
        auto const brokerBeforePay = env.le(broker.brokerKeylet());
        auto const loanBeforePay = env.le(loanKeylet);
        BEAST_EXPECT(vaultBeforePay && brokerBeforePay && loanBeforePay);
        Number const totalValueBeforePay = loanBeforePay->at(sfTotalValueOutstanding);
        Number const assetsTotalBeforePay = vaultBeforePay->at(sfAssetsTotal);
        Number const debtTotalBeforePay = brokerBeforePay->at(sfDebtTotal);

        STAmount const paymentAmount{
            xrpAsset, roundPeriodicPayment(xrpAsset, state.periodicPayment, state.loanScale)};
        env(pay(borrower, loanKeylet.key, paymentAmount), Ter(tesSUCCESS));
        env.close();

        auto const vaultAfterPay = env.le(broker.vaultKeylet());
        auto const brokerAfterPay = env.le(broker.brokerKeylet());
        auto const loanAfterPay = env.le(loanKeylet);
        BEAST_EXPECT(vaultAfterPay && brokerAfterPay && loanAfterPay);
        Number const totalValueAfterPay = loanAfterPay->at(sfTotalValueOutstanding);
        Number const assetsTotalDeltaPay =
            Number(vaultAfterPay->at(sfAssetsTotal)) - assetsTotalBeforePay;
        Number const debtTotalDeltaPay =
            Number(brokerAfterPay->at(sfDebtTotal)) - debtTotalBeforePay;
        Number const totalValueDeltaPay = totalValueAfterPay - totalValueBeforePay;

        // A regular, on-time payment has valueChange == 0, so instant-recognition
        // AssetsTotal is untouched and DebtTotal mirrors TotalValueOutstanding.
        BEAST_EXPECTS(
            assetsTotalDeltaPay == beast::kZero,
            "legacy vault regular payment must not change AssetsTotal; delta=" +
                to_string(assetsTotalDeltaPay));
        BEAST_EXPECTS(
            debtTotalDeltaPay == totalValueDeltaPay,
            "legacy vault DebtTotal delta must mirror TotalValueOutstanding delta; "
            "debtTotalDelta=" +
                to_string(debtTotalDeltaPay) + " totalValueDelta=" + to_string(totalValueDeltaPay));

        // ---- LoanManage: impair, then default -- instant-recognition exposure expected ----
        auto const loanBeforeImpair = env.le(loanKeylet);
        BEAST_EXPECT(loanBeforeImpair);
        Number const totalValueBeforeImpair = loanBeforeImpair->at(sfTotalValueOutstanding);
        Number const managementFeeBeforeImpair = loanBeforeImpair->at(sfManagementFeeOutstanding);
        Number const expectedExposure = totalValueBeforeImpair - managementFeeBeforeImpair;

        // With fixCleanup3_4_0, impairment is only allowed once the
        // payment is late. After the earlier LoanPay the due date advanced by
        // one interval, so use the current due date rather than startDate.
        std::uint32_t const dueDateBeforeImpair = loanBeforeImpair->at(sfNextPaymentDueDate);
        env.close(NetClock::time_point{NetClock::duration{dueDateBeforeImpair}} + 1s);

        env(manage(lender, loanKeylet.key, tfLoanImpair), Ter(tesSUCCESS));
        env.close();

        env.close(
            NetClock::time_point{NetClock::duration{dueDateBeforeImpair}} +
            std::chrono::seconds(gracePeriod) + 60s);

        auto const vaultBeforeDefault = env.le(broker.vaultKeylet());
        auto const brokerBeforeDefault = env.le(broker.brokerKeylet());
        BEAST_EXPECT(vaultBeforeDefault && brokerBeforeDefault);
        Number const debtTotalBeforeDefault = brokerBeforeDefault->at(sfDebtTotal);
        Number const lossBeforeDefault = vaultBeforeDefault->at(sfLossUnrealized);

        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        auto const vaultAfterDefault = env.le(broker.vaultKeylet());
        auto const brokerAfterDefault = env.le(broker.brokerKeylet());
        BEAST_EXPECT(vaultAfterDefault && brokerAfterDefault);
        Number const debtTotalDeltaDefault =
            Number(brokerAfterDefault->at(sfDebtTotal)) - debtTotalBeforeDefault;
        Number const lossDeltaDefault =
            Number(vaultAfterDefault->at(sfLossUnrealized)) - lossBeforeDefault;

        BEAST_EXPECTS(
            debtTotalDeltaDefault == -expectedExposure,
            "legacy vault default must reduce DebtTotal by instant-recognition exposure; delta=" +
                to_string(debtTotalDeltaDefault) + " expected=" + to_string(expectedExposure));
        BEAST_EXPECTS(
            lossDeltaDefault == -expectedExposure,
            "legacy vault default must reverse the earlier impair's LossUnrealized exactly; "
            "delta=" +
                to_string(lossDeltaDefault) + " expected=" + to_string(expectedExposure));

        // Confirm the Vault's LEVersion truly never got set, throughout.
        {
            auto const vaultSle = env.le(broker.vaultKeylet());
            BEAST_EXPECT(vaultSle);
            BEAST_EXPECT(!vaultSle->isFieldPresent(sfLEVersion));
            BEAST_EXPECT(getVaultVersion(vaultSle) == VaultVersion::Legacy);
        }
    }

    // 4. End-to-end trajectory: LoanSet -> 2 LoanPays -> LoanManage(default),
    // entirely under the amendment, with independently hand-computed
    // expected AssetsTotal/DebtTotal/LossUnrealized/CoverAvailable values at
    // each step. 0% interest keeps the arithmetic exact and tractable; the
    // divergence from instant interest recognition is already covered directly by
    // testCashBasisLoanSetOrigination/LoanPay/LoanManage above, so this test
    // focuses purely on an independent, from-scratch trajectory check.
    void
    testCashBasisEndToEndTrajectory()
    {
        testcase("cash-basis: end-to-end trajectory");

        using namespace jtx;
        using namespace loan;
        using namespace std::chrono_literals;

        PrettyAsset const xrpAsset{xrpIssue(), 1'000'000};
        BrokerParameters const brokerParams{
            .vaultDeposit = 100'000,
            .managementFeeRate = TenthBips16{0},
        };

        FeatureBitset const features{all_ | featureLendingProtocolV1_1};
        Env env(*this, withoutFixedPrecision(features));

        Account const lender{"lender"};
        Account const borrower{"borrower"};
        env.fund(XRP(10'000'000), lender, borrower);
        env.close();

        BrokerInfo const broker =
            createVaultAndBrokerBeforeFix(env, features, xrpAsset, lender, brokerParams);

        // Hand computation (all values in XRP, drops == 1e-6 XRP):
        //   Vault:  AssetsTotal starts at 100'000 (the deposit).
        //   Broker: DebtTotal starts at 0, CoverAvailable starts at 1'000
        //           (BrokerParameters::defaults().coverDeposit).
        auto const vaultKeylet = broker.vaultKeylet();
        auto const brokerKeylet = broker.brokerKeylet();

        // All the "human XRP unit" constants below (e.g. `100'000`) are
        // converted to raw native (drops) values via xrpAsset(...), since
        // that's how the ledger fields are actually denominated.
        auto const checkVaultBroker = [&](Number const& assetsTotalUnits,
                                          Number const& debtTotalUnits,
                                          Number const& lossUnrealizedUnits,
                                          Number const& coverAvailableUnits,
                                          char const* step) {
            Number const assetsTotal = xrpAsset(assetsTotalUnits).value();
            Number const debtTotal = xrpAsset(debtTotalUnits).value();
            Number const lossUnrealized = xrpAsset(lossUnrealizedUnits).value();
            Number const coverAvailable = xrpAsset(coverAvailableUnits).value();

            auto const vaultSle = env.le(vaultKeylet);
            auto const brokerSle = env.le(brokerKeylet);
            BEAST_EXPECT(vaultSle && brokerSle);
            BEAST_EXPECTS(
                vaultSle->at(sfAssetsTotal) == assetsTotal,
                std::string(step) + ": AssetsTotal expected " + to_string(assetsTotal) + " got " +
                    to_string(Number(vaultSle->at(sfAssetsTotal))));
            BEAST_EXPECTS(
                brokerSle->at(sfDebtTotal) == debtTotal,
                std::string(step) + ": DebtTotal expected " + to_string(debtTotal) + " got " +
                    to_string(Number(brokerSle->at(sfDebtTotal))));
            BEAST_EXPECTS(
                vaultSle->at(sfLossUnrealized) == lossUnrealized,
                std::string(step) + ": LossUnrealized expected " + to_string(lossUnrealized) +
                    " got " + to_string(Number(vaultSle->at(sfLossUnrealized))));
            BEAST_EXPECTS(
                brokerSle->at(sfCoverAvailable) == coverAvailable,
                std::string(step) + ": CoverAvailable expected " + to_string(coverAvailable) +
                    " got " + to_string(Number(brokerSle->at(sfCoverAvailable))));
        };

        checkVaultBroker(100'000, 0, 0, 1'000, "before LoanSet");

        // Loan: principal=1200, 0% interest, 12 payments of 100 each, no fees.
        Number const principalRequest{1'200};
        std::uint32_t const paymentTotal = 12;
        std::uint32_t const paymentInterval = 600;
        std::uint32_t const gracePeriod = 60;

        auto const brokerBeforeLoan = env.le(brokerKeylet);
        BEAST_EXPECT(brokerBeforeLoan);
        auto const loanSequence = brokerBeforeLoan->at(sfLoanSequence);
        auto const loanKeylet = keylet::loan(broker.brokerID, SeqProxy::rawSequence(loanSequence));

        LoanParameters const loanParams{
            .account = borrower,
            .counter = lender,
            .principalRequest = principalRequest,
            .interest = TenthBips32{0},
            .payTotal = paymentTotal,
            .payInterval = paymentInterval,
            .gracePd = gracePeriod,
        };
        env(loanParams(env, broker));
        env.close();

        // Origination (cash-basis): AssetsTotal += 0, DebtTotal += principal.
        checkVaultBroker(100'000, 1'200, 0, 1'000, "after LoanSet");

        LoanState const state = getCurrentState(env, broker, loanKeylet);
        BEAST_EXPECT(state.periodicPayment == xrpAsset(100).value());

        // Payment 1: principalPaid=100, interestPaid=0.
        //   AssetsTotal += 0; DebtTotal -= 100.
        env(pay(borrower, loanKeylet.key, xrpAsset(100).value()), Ter(tesSUCCESS));
        env.close();
        checkVaultBroker(100'000, 1'100, 0, 1'000, "after payment 1");

        // Payment 2: same as above.
        env(pay(borrower, loanKeylet.key, xrpAsset(100).value()), Ter(tesSUCCESS));
        env.close();
        checkVaultBroker(100'000, 1'000, 0, 1'000, "after payment 2");

        // Default (no impair): principalOutstanding remaining is 1'000.
        //   totalDefaultAmount (cash-basis) = PrincipalOutstanding = 1'000.
        //   minimumCover = DebtTotal(1'000) * coverRateMin(10%) = 100.
        //   covered = min(minimumCover * coverRateLiquidation(25%), totalDefaultAmount)
        //           = min(25, 1'000) = 25.
        //   defaultCovered = min(covered, CoverAvailable(1'000)) = 25.
        //   vaultDefaultAmount = 1'000 - 25 = 975.
        //   DebtTotal -= 1'000 -> 0.  CoverAvailable -= 25 -> 975.
        //   AssetsTotal -= 975 -> 99'025.  LossUnrealized unaffected (never impaired).
        auto const loanBeforeDefault = env.le(loanKeylet);
        BEAST_EXPECT(loanBeforeDefault);
        BEAST_EXPECT(
            Number(loanBeforeDefault->at(sfPrincipalOutstanding)) == xrpAsset(1'000).value());

        env.close(state.startDate + std::chrono::seconds((3 * paymentInterval) + gracePeriod) + 1s);

        env(manage(lender, loanKeylet.key, tfLoanDefault), Ter(tesSUCCESS));
        env.close();

        checkVaultBroker(99'025, 0, 0, 975, "after LoanManage(default)");
    }

    // Broker settings for the tests below: no cover requirement, no debt
    // limit and no management fee, so all of a loan's interest goes to the
    // vault. The redemption offset only applies to the closed-ended vault a
    // CashBasis broker needs, and leaves room for a payment that is more than
    // 20 years late.
    static BrokerParameters
    makeUncoveredBrokerParameters(Number const& vaultDeposit)
    {
        return {
            .vaultDeposit = vaultDeposit,
            .debtMax = 0,
            .coverRateMin = TenthBips32{0},
            .coverDeposit = 0,
            .managementFeeRate = TenthBips16{0},
            .coverRateLiquidation = TenthBips32{0},
            .redemptionOffset = 946'000'000,
        };
    }

    // Opens a loan with one payment for borrower, countersigned by lender, and
    // returns its keylet.
    static Keylet
    openSinglePaymentLoan(
        jtx::Env& env,
        BrokerInfo const& broker,
        jtx::Account const& lender,
        jtx::Account const& borrower,
        Number const& principal,
        TenthBips32 interestRate,
        TenthBips32 lateInterestRate,
        std::uint32_t paymentInterval)
    {
        using namespace jtx;
        using namespace loan;

        Keylet const loanKeylet = keylet::loan(
            broker.brokerID,
            SeqProxy::rawSequence(env.le(broker.brokerKeylet())->at(sfLoanSequence)));
        env(set(borrower, broker.brokerID, principal),
            kInterestRate(interestRate),
            kLateInterestRate(lateInterestRate),
            kGracePeriod(60),
            kPaymentInterval(paymentInterval),
            kPaymentTotal(1),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2));
        env.close();
        return loanKeylet;
    }

    // A Legacy or CashBasis Vault stores AssetsTotal, and a late payment adds
    // its late interest to that total. Here the borrower pays the late
    // interest of the second loan partly with the XRP it borrowed in the third
    // loan, so that XRP is counted both as cash and as lent out. The payment
    // would take AssetsTotal above the largest XRP amount, 10^17 drops, while
    // the vault itself holds less than that. The vault cannot store such a
    // total.
    //
    // Pre-fixLendingProtocolV1_2: LoanPay throws when it rounds the stored total to
    // the asset, and the transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecLIMIT_EXCEEDED.
    void
    testLatePaymentTakesAssetsTotalAboveXrpRange()
    {
        using namespace jtx;
        using namespace loan;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange: an XRP vault with 9 * 10^15 drops, all of it lent to
            // the borrower in three loans with a LateInterestRate of 100%.
            Env env(*this, withoutFixedPrecision(features));
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(9'100'000'000LL), lender);
            env.fund(XRP(90'000'000'000LL), borrower);
            env.close();
            PrettyAsset const asset{xrpIssue()};
            BrokerInfo const broker = createVaultAndBrokerBeforeFix(
                env,
                features,
                asset,
                lender,
                makeUncoveredBrokerParameters(Number{9'000'000'000'000'000LL}));
            TenthBips32 const noInterest{0};
            TenthBips32 const lateInterestRate{percentageToTenthBips(100)};
            Keylet const firstLoan = openSinglePaymentLoan(
                env,
                broker,
                lender,
                borrower,
                Number{100'000'000'000'000LL},
                noInterest,
                lateInterestRate,
                120);
            Keylet const secondLoan = openSinglePaymentLoan(
                env,
                broker,
                lender,
                borrower,
                Number{4'400'000'000'000'000LL},
                noInterest,
                lateInterestRate,
                120);
            openSinglePaymentLoan(
                env,
                broker,
                lender,
                borrower,
                Number{4'500'000'000'000'000LL},
                noInterest,
                lateInterestRate,
                120);

            // The loans are 20.5 years late. The first loan is paid with its
            // late interest, about 2.15 * 10^15 drops in all. AssetsTotal is
            // then about 1.1 * 10^16 drops.
            std::uint32_t const dueDate = env.le(firstLoan)->at(sfNextPaymentDueDate);
            std::chrono::seconds const late{646'488'000};
            env.close(NetClock::time_point{NetClock::duration{dueDate}} + late);
            env(
                pay(borrower,
                    firstLoan.key,
                    asset(Number{3'000'000'000'000'000LL}).value(),
                    tfLoanLatePayment));
            env.close();

            // Act and Assert: the second loan is due about 9.46 * 10^16 drops,
            // which the borrower holds. About 9.02 * 10^16 drops of it is late
            // interest, which would take AssetsTotal to about 1.01 * 10^17
            // drops.
            env(pay(borrower,
                    secondLoan.key,
                    asset(Number{95'000'000'000'000'000LL}).value(),
                    tfLoanLatePayment),
                Ter(expected));
        };

        for (bool const cashBasis : {false, true})
        {
            FeatureBitset const features = cashBasis ? all_ | featureLendingProtocolV1_1 : all_;
            std::string const name = std::string(cashBasis ? "CashBasis" : "Legacy") +
                " vault: LoanPay takes AssetsTotal above the largest XRP amount";
            testcase(name + " (pre-fixLendingProtocolV1_2)");
            runScenario(features - fixLendingProtocolV1_2, tefEXCEPTION);
            testcase(name + " (post-fixLendingProtocolV1_2)");
            runScenario(features, tecLIMIT_EXCEEDED);
        }
    }

    // Creates a Legacy XRP vault with 6 * 10^15 drops and lends 1.6 * 10^15
    // drops of it at 100% with one payment after 943,000,000 seconds. A Legacy
    // Vault adds a loan's interest to AssetsTotal when the loan is made. This
    // loan's interest is about 4.78 * 10^16 drops, so AssetsTotal is about
    // 5.38 * 10^16 drops afterwards.
    BrokerInfo
    createLegacyVaultWithInterestCounted(
        jtx::Env& env,
        jtx::Account const& lender,
        jtx::Account const& borrower)
    {
        using namespace jtx;

        PrettyAsset const asset{xrpIssue()};
        BrokerInfo const broker{
            createVaultAndBroker(
                env, asset, lender, makeUncoveredBrokerParameters(Number{6'000'000'000'000'000LL})),
        };
        openSinglePaymentLoan(
            env,
            broker,
            lender,
            borrower,
            Number{1'600'000'000'000'000LL},
            TenthBips32{percentageToTenthBips(100)},
            TenthBips32{0},
            943'000'000);
        return broker;
    }

    // A Legacy Vault adds a loan's interest to AssetsTotal when the loan is
    // made. With the interest of one loan already counted, a second loan takes
    // AssetsTotal above the largest XRP amount, 10^17 drops. The second loan's
    // own total value and the broker's DebtTotal both still fit. A CashBasis
    // Vault adds nothing to AssetsTotal when a loan is made, so it has no such
    // case.
    //
    // Pre-fixLendingProtocolV1_2: LoanSet throws when it rounds the stored total to
    // the asset, and the transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecLIMIT_EXCEEDED.
    void
    testLegacyLoanSetTakesAssetsTotalAboveXrpRange()
    {
        using namespace jtx;
        using namespace loan;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange
            Env env(*this, features);
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(6'100'000'000LL), lender);
            env.fund(XRP(1'000'000), borrower);
            env.close();
            BrokerInfo const broker = createLegacyVaultWithInterestCounted(env, lender, borrower);

            // Act and Assert: a second loan on the same terms adds another
            // 4.78 * 10^16 drops of interest, which would take AssetsTotal to
            // about 1.017 * 10^17 drops. DebtTotal would be about
            // 9.89 * 10^16 drops.
            env(set(borrower, broker.brokerID, Number{1'600'000'000'000'000LL}),
                kInterestRate(percentageToTenthBips(100)),
                kGracePeriod(60),
                kPaymentInterval(943'000'000),
                kPaymentTotal(1),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(expected));
        };

        testcase(
            "Legacy vault: LoanSet takes AssetsTotal above the largest XRP amount "
            "(pre-fixLendingProtocolV1_2)");
        runScenario(all_ - fixLendingProtocolV1_2, tefEXCEPTION);
        testcase(
            "Legacy vault: LoanSet takes AssetsTotal above the largest XRP amount "
            "(post-fixLendingProtocolV1_2)");
        runScenario(all_, tecLIMIT_EXCEEDED);
    }

    // The DebtTotal of a Legacy Vault's broker counts the interest of every
    // loan. With one loan already counted, a second loan takes DebtTotal above
    // the largest XRP amount, 10^17 drops, while the second loan's own total
    // value still fits. The broker's CoverRateMinimum is 100%, so the minimum
    // cover is the new DebtTotal, and no cover the broker is able to hold can
    // meet it.
    //
    // Pre-fixLendingProtocolV1_2: LoanSet throws when it rounds the minimum cover to
    // the asset, and the transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecINSUFFICIENT_FUNDS.
    void
    testLegacyLoanSetTakesMinimumCoverAboveXrpRange()
    {
        using namespace jtx;
        using namespace loan;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange: a Legacy XRP vault with 6 * 10^15 drops, and a broker
            // with a CoverRateMinimum of 100% that holds 5 * 10^16 drops of
            // cover. The first loan lends 1.6 * 10^15 drops at 100% with one
            // payment after 943,000,000 seconds. Its interest is about
            // 4.78 * 10^16 drops, so DebtTotal is about 4.94 * 10^16 drops,
            // which the cover meets.
            Env env(*this, features);
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(56'100'000'000LL), lender);
            env.fund(XRP(1'000'000), borrower);
            env.close();
            PrettyAsset const asset{xrpIssue()};
            BrokerParameters brokerParameters =
                makeUncoveredBrokerParameters(Number{6'000'000'000'000'000LL});
            brokerParameters.coverRateMin = TenthBips32{percentageToTenthBips(100)};
            brokerParameters.coverRateLiquidation = TenthBips32{percentageToTenthBips(100)};
            BrokerInfo const broker{createVaultAndBroker(env, asset, lender, brokerParameters)};
            env(loan_broker::coverDeposit(
                lender, broker.brokerID, asset(Number{50'000'000'000'000'000LL}).value()));
            env.close();
            openSinglePaymentLoan(
                env,
                broker,
                lender,
                borrower,
                Number{1'600'000'000'000'000LL},
                TenthBips32{percentageToTenthBips(100)},
                TenthBips32{0},
                943'000'000);

            // Act and Assert: a second loan of 1.7 * 10^15 drops on the same
            // terms has a total value of about 5.25 * 10^16 drops, which would
            // take DebtTotal to about 1.02 * 10^17 drops.
            env(set(borrower, broker.brokerID, Number{1'700'000'000'000'000LL}),
                kInterestRate(percentageToTenthBips(100)),
                kGracePeriod(60),
                kPaymentInterval(943'000'000),
                kPaymentTotal(1),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(expected));
        };

        testcase(
            "Legacy vault: LoanSet takes the minimum cover above the largest XRP amount "
            "(pre-fixLendingProtocolV1_2)");
        runScenario(all_ - fixLendingProtocolV1_2, tefEXCEPTION);
        testcase(
            "Legacy vault: LoanSet takes the minimum cover above the largest XRP amount "
            "(post-fixLendingProtocolV1_2)");
        runScenario(all_, tecINSUFFICIENT_FUNDS);
    }

    // A deposit adds its amount to the stored AssetsTotal of a Legacy Vault.
    // With the interest of a loan already counted, a deposit that the
    // depositor can pay for takes AssetsTotal above the largest XRP amount,
    // 10^17 drops, while the vault itself would hold far less than that.
    //
    // Pre-fixLendingProtocolV1_2: VaultDeposit throws when it rounds the stored total
    // to the asset, and the transaction fails with tefEXCEPTION.
    // Post-fixLendingProtocolV1_2: the transaction fails with tecLIMIT_EXCEEDED.
    void
    testLegacyDepositTakesAssetsTotalAboveXrpRange()
    {
        using namespace jtx;

        auto const runScenario = [this](FeatureBitset const& features, TER expected) {
            // Arrange
            Env env(*this, features);
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            Account const depositor{"depositor"};
            env.fund(XRP(6'100'000'000LL), lender);
            env.fund(XRP(1'000'000), borrower);
            env.fund(XRP(48'000'000'000LL), depositor);
            env.close();
            BrokerInfo const broker = createLegacyVaultWithInterestCounted(env, lender, borrower);
            Vault const vault{env};

            // Act and Assert: a deposit of 4.7 * 10^16 drops would take
            // AssetsTotal to about 1.008 * 10^17 drops.
            env(vault.deposit({
                    .depositor = depositor,
                    .id = broker.vaultID,
                    .amount = broker.asset(Number{47'000'000'000'000'000LL}),
                }),
                Ter(expected));
        };

        testcase(
            "Legacy vault: VaultDeposit takes AssetsTotal above the largest XRP amount "
            "(pre-fixLendingProtocolV1_2)");
        runScenario(all_ - fixLendingProtocolV1_2, tefEXCEPTION);
        testcase(
            "Legacy vault: VaultDeposit takes AssetsTotal above the largest XRP amount "
            "(post-fixLendingProtocolV1_2)");
        runScenario(all_, tecLIMIT_EXCEEDED);
    }

    // The periodic payment of a zero-interest loan is the principal divided by
    // PaymentTotal, rounded to 19 digits, and the loan's value used to be
    // that payment times PaymentTotal. For an MPT principal that needs all 19
    // digits the product lands a unit above or below the principal.
    //
    // Pre-fixLendingProtocolV1_2: a value above the principal fails LoanSet with
    // tecINTERNAL. A value below it is stored on a Legacy Vault, as a loan
    // with negative interest, and fails the ValidLoan invariant on a CashBasis
    // Vault.
    // Post-fixLendingProtocolV1_2: the value is the principal. The loan is made and
    // is repaid in PaymentTotal payments.
    void
    testZeroRateLoanValueIsPrincipal()
    {
        using namespace jtx;
        using namespace loan;

        struct ZeroRateLoan
        {
            std::string name;
            Number principal;
            std::uint32_t paymentTotal = 0;
        };
        ZeroRateLoan const above{
            .name = "value rounds above the principal",
            .principal = Number{907'570'483'007'799'151LL},
            .paymentTotal = 97,
        };
        ZeroRateLoan const below{
            .name = "value rounds below the principal",
            .principal = Number{3'540'366'499'464'081'913LL},
            .paymentTotal = 30,
        };

        // valueOffset is the loan's TotalValueOutstanding less its principal
        // when the loan is made.
        auto const runScenario = [this](
                                     FeatureBitset const& features,
                                     ZeroRateLoan const& terms,
                                     TER expected,
                                     Number const& valueOffset) {
            // Arrange: an MPT vault with 4 * 10^18 units and a broker with no
            // cover requirement and no management fee.
            Env env(*this, withoutFixedPrecision(features));
            Account const issuer{"issuer"};
            Account const lender{"lender"};
            Account const borrower{"borrower"};
            env.fund(XRP(1'000'000), issuer, lender, borrower);
            env.close();
            Number const vaultDeposit{4'000'000'000'000'000'000LL};
            BrokerParameters brokerParameters = makeUncoveredBrokerParameters(vaultDeposit);
            brokerParameters.mptAssetScale = 1;
            PrettyAsset const asset =
                createAsset(env, AssetType::MPT, brokerParameters, issuer, lender, borrower);
            env(pay(issuer, lender, asset(vaultDeposit)));
            env.close();
            BrokerInfo const broker =
                createVaultAndBrokerBeforeFix(env, features, asset, lender, brokerParameters);
            Keylet const loanKeylet = keylet::loan(
                broker.brokerID,
                SeqProxy::rawSequence(env.le(broker.brokerKeylet())->at(sfLoanSequence)));

            // Act
            env(set(borrower, broker.brokerID, terms.principal),
                kGracePeriod(60),
                kPaymentInterval(60),
                kPaymentTotal(terms.paymentTotal),
                Sig(sfCounterpartySignature, lender),
                Fee(env.current()->fees().base * 2),
                Ter(expected));
            env.close();

            // Assert
            auto const loanSle = env.le(loanKeylet);
            if (!isTesSuccess(expected))
            {
                BEAST_EXPECT(!loanSle);
                return;
            }
            if (!BEAST_EXPECT(loanSle))
                return;
            BEAST_EXPECT(loanSle->at(sfPrincipalOutstanding) == terms.principal);
            BEAST_EXPECT(loanSle->at(sfTotalValueOutstanding) == terms.principal + valueOffset);
            if (valueOffset != beast::kZero)
                return;

            // Every payment is the periodic payment rounded up, and the last
            // one is what is left.
            STAmount const instalment{
                asset.raw(),
                roundPeriodicPayment(
                    asset.raw(), loanSle->at(sfPeriodicPayment), loanSle->at(sfLoanScale)),
            };
            for (std::uint32_t payment = 0; payment < terms.paymentTotal; ++payment)
            {
                auto const current = env.le(loanKeylet);
                BEAST_EXPECT(current->at(sfPaymentRemaining) == terms.paymentTotal - payment);
                STAmount const outstanding{asset.raw(), current->at(sfTotalValueOutstanding)};
                env(pay(borrower, loanKeylet.key, std::min(instalment, outstanding)));
                env.close();
            }
            auto const paidLoan = env.le(loanKeylet);
            if (!BEAST_EXPECT(paidLoan))
                return;
            BEAST_EXPECT(paidLoan->at(sfPaymentRemaining) == 0);
            BEAST_EXPECT(paidLoan->at(sfPrincipalOutstanding) == beast::kZero);
            BEAST_EXPECT(paidLoan->at(sfTotalValueOutstanding) == beast::kZero);
            BEAST_EXPECT(env.balance(borrower, asset).value() == beast::kZero);
            auto const vault = env.le(broker.vaultKeylet());
            BEAST_EXPECT(vault->at(sfAssetsAvailable) == vaultDeposit);
            BEAST_EXPECT(vault->at(sfAssetsTotal) == vaultDeposit);
            BEAST_EXPECT(env.le(broker.brokerKeylet())->at(sfDebtTotal) == beast::kZero);
        };

        for (bool const cashBasis : {false, true})
        {
            FeatureBitset const features = cashBasis ? all_ | featureLendingProtocolV1_1 : all_;
            std::string const vaultName =
                std::string(cashBasis ? "CashBasis" : "Legacy") + " vault: zero-interest loan, ";

            testcase(vaultName + above.name + " (pre-fixLendingProtocolV1_2)");
            runScenario(features - fixLendingProtocolV1_2, above, tecINTERNAL, Number{0});
            testcase(vaultName + above.name + " (post-fixLendingProtocolV1_2)");
            runScenario(features, above, tesSUCCESS, Number{0});

            testcase(vaultName + below.name + " (pre-fixLendingProtocolV1_2)");
            runScenario(
                features - fixLendingProtocolV1_2,
                below,
                cashBasis ? TER{tecINVARIANT_FAILED} : TER{tesSUCCESS},
                Number{-1});
            testcase(vaultName + below.name + " (post-fixLendingProtocolV1_2)");
            runScenario(features, below, tesSUCCESS, Number{0});
        }
    }

public:
    void
    run() override
    {
        testCashBasisLoanSetOrigination();
        testCashBasisLoanPay();
        testVaultSetWhileAssetsTotalExceedsMaximum();
        testCashBasisLoanSetAfterInterestExceedsCap();
        testCashBasisLoanManage();
        testLegacyVaultKeepsInstantRecognitionAfterAmendmentEnabled();
        testCashBasisEndToEndTrajectory();
        testLatePaymentTakesAssetsTotalAboveXrpRange();
        testLegacyLoanSetTakesAssetsTotalAboveXrpRange();
        testLegacyLoanSetTakesMinimumCoverAboveXrpRange();
        testLegacyDepositTakesAssetsTotalAboveXrpRange();
        testZeroRateLoanValueIsPrincipal();
    }
};

BEAST_DEFINE_TESTSUITE(LoanCashBasis, tx, xrpl);

}  // namespace xrpl::test
