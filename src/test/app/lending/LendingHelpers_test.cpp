#include <xrpl/beast/unit_test/suite.h>
// DO NOT REMOVE
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/fee.h>
#include <test/jtx/pay.h>
#include <test/jtx/sig.h>
#include <test/jtx/vault.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/beast/xor_shift_engine.h>
#include <xrpl/ledger/helpers/LendingHelpers.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTakesAsset.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/SystemParameters.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/Units.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class LendingHelpers_test : public beast::unit_test::Suite
{
    void
    testComputePaymentFactor()
    {
        using namespace jtx;
        using namespace xrpl::detail;
        Env const env{*this};
        auto const& rules = env.current()->rules();
        struct TestCase
        {
            std::string name;
            Number periodicRate;
            std::uint32_t paymentsRemaining;
            Number expectedPaymentFactor;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero periodic rate",
                .periodicRate = Number{0},
                .paymentsRemaining = 4,
                .expectedPaymentFactor = Number{25, -2},
            },  // 1/4 = 0.25
            {
                .name = "One payment remaining",
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 1,
                .expectedPaymentFactor = Number{105, -2},
            },  // 0.05/1 = 1.05
            {
                .name = "Multiple payments remaining",
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 3,
                .expectedPaymentFactor = Number{3672085646312450436, -19},
            },  // from calc
            {
                .name = "Zero payments remaining",
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 0,
                .expectedPaymentFactor = Number{0},
            },  // edge case
        };

        for (auto const& tc : testCases)
        {
            testcase("computePaymentFactor: " + tc.name);

            auto const computedPaymentFactor =
                computePaymentFactor(rules, tc.periodicRate, tc.paymentsRemaining);
            BEAST_EXPECTS(
                computedPaymentFactor == tc.expectedPaymentFactor,
                "Payment factor mismatch: expected " + to_string(tc.expectedPaymentFactor) +
                    ", got " + to_string(computedPaymentFactor));
        }
    }

    void
    testLoanPeriodicPayment()
    {
        using namespace jtx;
        using namespace xrpl::detail;
        Env const env{*this};
        auto const& rules = env.current()->rules();

        struct TestCase
        {
            std::string name;
            Number principalOutstanding;
            Number periodicRate;
            std::uint32_t paymentsRemaining;
            Number expectedPeriodicPayment;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero principal outstanding",
                .principalOutstanding = Number{0},
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 5,
                .expectedPeriodicPayment = Number{0},
            },
            {
                .name = "Zero payments remaining",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 0,
                .expectedPeriodicPayment = Number{0},
            },
            {
                .name = "Zero periodic rate",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{0},
                .paymentsRemaining = 4,
                .expectedPeriodicPayment = Number{250},
            },
            {
                .name = "Standard case",
                .principalOutstanding = Number{1'000},
                .periodicRate = loanPeriodicRate(TenthBips32(100'000), 30 * 24 * 60 * 60),
                .paymentsRemaining = 3,
                .expectedPeriodicPayment = Number{3895690663961232646, -16},  // from calc
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("loanPeriodicPayment: " + tc.name);

            auto const computedPeriodicPayment = loanPeriodicPayment(
                rules, tc.principalOutstanding, tc.periodicRate, tc.paymentsRemaining);
            BEAST_EXPECTS(
                computedPeriodicPayment == tc.expectedPeriodicPayment,
                "Periodic payment mismatch: expected " + to_string(tc.expectedPeriodicPayment) +
                    ", got " + to_string(computedPeriodicPayment));
        }
    }

    void
    testLoanPrincipalFromPeriodicPayment()
    {
        using namespace jtx;
        using namespace xrpl::detail;
        Env const env{*this};
        auto const& rules = env.current()->rules();

        struct TestCase
        {
            std::string name;
            Number periodicPayment;
            Number periodicRate;
            std::uint32_t paymentsRemaining;
            Number expectedPrincipalOutstanding;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero periodic payment",
                .periodicPayment = Number{0},
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 5,
                .expectedPrincipalOutstanding = Number{0},
            },
            {
                .name = "Zero payments remaining",
                .periodicPayment = Number{1'000},
                .periodicRate = Number{5, -2},
                .paymentsRemaining = 0,
                .expectedPrincipalOutstanding = Number{0},
            },
            {
                .name = "Zero periodic rate",
                .periodicPayment = Number{250},
                .periodicRate = Number{0},
                .paymentsRemaining = 4,
                .expectedPrincipalOutstanding = Number{1'000},
            },
            {
                .name = "Standard case",
                .periodicPayment = Number{3895690663961232646, -16},  // from calc
                .periodicRate = loanPeriodicRate(TenthBips32(100'000), 30 * 24 * 60 * 60),
                .paymentsRemaining = 3,
                .expectedPrincipalOutstanding = Number{1'000},
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("loanPrincipalFromPeriodicPayment: " + tc.name);

            auto const computedPrincipalOutstanding = loanPrincipalFromPeriodicPayment(
                rules, tc.periodicPayment, tc.periodicRate, tc.paymentsRemaining);
            BEAST_EXPECTS(
                computedPrincipalOutstanding == tc.expectedPrincipalOutstanding,
                "Principal outstanding mismatch: expected " +
                    to_string(tc.expectedPrincipalOutstanding) + ", got " +
                    to_string(computedPrincipalOutstanding));
        }
    }

    void
    testComputePowerMinusOne()
    {
        using namespace jtx;
        using namespace xrpl::detail;

        // Edge cases.
        {
            testcase("computePowerMinusOne: zero rate returns zero");
            BEAST_EXPECT(computePowerMinusOne(0, 5) == 0);
        }
        {
            testcase("computePowerMinusOne: zero paymentsRemaining returns zero");
            Number const fivePercent{5, -2};
            BEAST_EXPECT(computePowerMinusOne(fivePercent, 0) == 0);
        }
        // (1.05)^3 - 1 = 0.157625, computed independently by hand.
        {
            testcase("computePowerMinusOne: standard case (1.05)^3 - 1 = 0.157625");
            Number const r{5, -2};
            Number const expected{157625, -6};
            BEAST_EXPECT(computePowerMinusOne(r, 3) == expected);
        }
        // (1+1)^1 - 1 = 1.
        {
            testcase("computePowerMinusOne: r=1, n=1");
            BEAST_EXPECT(computePowerMinusOne(1, 1) == 1);
        }

        // Property check at near-zero rate (the bug regime): for n=2 the
        // mathematical identity is `(1+r)^2 - 1 = 2r + r^2`. We compute
        // `2r + r^2` by direct multiplication in Number arithmetic — a
        // path that doesn't share any code with the binomial loop — and
        // assert the two paths agree.
        {
            testcase("computePowerMinusOne: near-zero rate matches independent 2r + r^2");
            // r = 1 TenthBips32 over 600s payment interval, computed
            // independently below using xrpl::detail::loanPeriodicRate.
            Number const r = loanPeriodicRate(TenthBips32{1}, 600);
            Number const independentExpected = 2 * r + r * r;  // (1+r)^2 - 1
            BEAST_EXPECT(computePowerMinusOne(r, 2) == independentExpected);
        }
        // Same property at n=3: (1+r)^3 - 1 = 3r + 3r^2 + r^3.
        {
            testcase("computePowerMinusOne: near-zero rate matches independent 3r + 3r^2 + r^3");
            Number const r = loanPeriodicRate(TenthBips32{1}, 600);
            Number const independentExpected = 3 * r + 3 * r * r + r * r * r;
            BEAST_EXPECT(computePowerMinusOne(r, 3) == independentExpected);
        }

        // Larger-n stress test for the loop's early-termination logic.
        // At very small r the binomial terms decrease by a factor of
        // ~r*(n-k)/(k+1) per step, so even at n=1000 the loop should
        // terminate in a small handful of iterations. Cross-check the
        // result against the hybrid (which dispatches to this same
        // binomial path when r*n < 1e-9).
        {
            testcase("computePowerMinusOne: large n, early termination matches hybrid output");
            // r*n = 1e-10 and 1e-12 — both clearly below the 1e-9 threshold.
            Number const r1{1, -13};
            std::uint32_t const n1 = 1'000;
            Number const r2{1, -15};
            std::uint32_t const n2 = 1'000;
            BEAST_EXPECT(computePowerMinusOne(r1, n1) == computePowerMinusOneHybrid(r1, n1));
            BEAST_EXPECT(computePowerMinusOne(r2, n2) == computePowerMinusOneHybrid(r2, n2));
            BEAST_EXPECT(computePowerMinusOne(r1, n1) > 0);
            BEAST_EXPECT(computePowerMinusOne(r2, n2) > 0);
        }
    }

    // Direct tests of `computePowerMinusOneHybrid`. Verifies the dispatcher
    // picks the right branch and produces the right result on each side
    // of the threshold.
    void
    testComputePowerMinusOneHybrid()
    {
        using namespace jtx;
        using namespace xrpl::detail;

        // Above threshold (r * n >= 1e-9): hybrid must agree with the closed
        // form `power(1+r, n) - 1` exactly (it is the closed form).
        {
            testcase("computePowerMinusOneHybrid: r*n >= 1e-9 uses closed form (bit-exact match)");

            struct AboveThreshold
            {
                std::string name;
                Number r;
                std::uint32_t n;
            };
            auto const cases = std::vector<AboveThreshold>{
                {.name = "r=5%, n=3", .r = Number{5, -2}, .n = 3},
                {.name = "r=0.1%, n=1000", .r = Number{1, -3}, .n = 1'000},
                {.name = "r=1e-7, n=100 (above threshold by 10x)", .r = Number{1, -7}, .n = 100},
            };
            for (auto const& tc : cases)
            {
                Number const closed = power(1 + tc.r, tc.n) - 1;
                Number const hybrid = computePowerMinusOneHybrid(tc.r, tc.n);
                BEAST_EXPECTS(
                    hybrid == closed,
                    tc.name + ": closed=" + to_string(closed) + ", hybrid=" + to_string(hybrid));
            }
        }

        // Below threshold (r * n < 1e-9): hybrid must agree with
        // `computePowerMinusOne` (the binomial expansion). At this regime
        // the closed form is provably wrong (cancellation); we verify the
        // dispatcher routes to the binomial path.
        {
            testcase(
                "computePowerMinusOneHybrid: r*n < 1e-9 uses binomial expansion (bit-exact match)");

            struct BelowThreshold
            {
                std::string name;
                Number r;
                std::uint32_t n;
            };
            auto const cases = std::vector<BelowThreshold>{
                // bug regime: r = 1 TenthBips32 over 600s payment interval
                // → r ≈ 1.9e-10, r*n ≈ 3.8e-10 < 1e-9.
                {
                    .name = "bug regime: r~1.9e-10, n=2",
                    .r = loanPeriodicRate(TenthBips32{1}, 600),
                    .n = 2,
                },
                {.name = "r=1e-12, n=100", .r = Number{1, -12}, .n = 100},
            };
            for (auto const& tc : cases)
            {
                Number const binom = computePowerMinusOne(tc.r, tc.n);
                Number const hybrid = computePowerMinusOneHybrid(tc.r, tc.n);
                BEAST_EXPECTS(
                    hybrid == binom,
                    tc.name + ": binom=" + to_string(binom) + ", hybrid=" + to_string(hybrid));
            }
        }

        // Edge cases.
        {
            testcase("computePowerMinusOneHybrid: edge cases");
            Number const fivePercent{5, -2};
            BEAST_EXPECT(computePowerMinusOneHybrid(0, 100) == 0);
            BEAST_EXPECT(computePowerMinusOneHybrid(fivePercent, 0) == 0);
            BEAST_EXPECT(computePowerMinusOneHybrid(0, 0) == 0);
        }

        // Threshold boundary: r*n = 1e-9 exactly. Hybrid uses `>=` against
        // the threshold, so this case must take the closed-form branch.
        // We also verify that the binomial path agrees with the closed
        // form to high precision at this crossover — confirming the
        // threshold is placed where both paths give "adequate" answers.
        {
            testcase("computePowerMinusOneHybrid: threshold boundary r*n = 1e-9");

            // Construct exactly r*n = 1e-9 with two distinct (r, n) pairs.
            struct Boundary
            {
                std::string name;
                Number r;
                std::uint32_t n;
            };
            auto const cases = std::vector<Boundary>{
                {.name = "r=1e-9, n=1", .r = Number{1, -9}, .n = 1},
                {.name = "r=1e-12, n=1000", .r = Number{1, -12}, .n = 1'000},
            };

            for (auto const& tc : cases)
            {
                Number const closed = power(1 + tc.r, tc.n) - 1;
                Number const hybrid = computePowerMinusOneHybrid(tc.r, tc.n);
                Number const binom = computePowerMinusOne(tc.r, tc.n);

                // At exact threshold, hybrid must take closed-form path:
                // bit-exact match with closed.
                BEAST_EXPECTS(
                    hybrid == closed,
                    tc.name + ": hybrid should equal closed at threshold; got hybrid=" +
                        to_string(hybrid) + ", closed=" + to_string(closed));

                // Closed-form and binomial must agree at the threshold to
                // within Number's post-subtraction precision (~10 sig
                // digits of `r*n = 1e-9`, i.e. ~1e-19 absolute error).
                Number const tolerance{1, -18};
                Number const diff = abs(closed - binom);
                BEAST_EXPECTS(
                    diff < tolerance,
                    tc.name + ": closed and binomial diverge at threshold by " + to_string(diff));
            }
        }
    }

    // Regression: at near-zero rate, `loanPrincipalFromPeriodicPayment`
    // must satisfy `principal <= periodicPayment * paymentsRemaining` for
    // any non-negative rate. The naive closed-form path violated this
    // bound due to catastrophic cancellation in `(1+r)^n - 1`.
    void
    testLoanPrincipalFromPeriodicPaymentNearZeroRate()
    {
        testcase("loanPrincipalFromPeriodicPayment: principal <= payment*n at near-zero rate");
        using namespace jtx;
        using namespace xrpl::detail;
        Env const env{*this};
        auto const& rules = env.current()->rules();

        // Inputs from the near-zero-rate LoanPay bug reproduction:
        //   InterestRate = 1 TenthBips32 (0.001 % per year),
        //   PaymentInterval = 600 s, principal = 100, 3 payments.
        // periodicRate is ~1.9e-10.
        auto const periodicRate = loanPeriodicRate(TenthBips32{1}, 600);
        auto const periodicPayment = loanPeriodicPayment(rules, 100, periodicRate, 3);

        for (auto const n : {3u, 2u, 1u})
        {
            auto const computed =
                loanPrincipalFromPeriodicPayment(rules, periodicPayment, periodicRate, n);
            auto const upperBound = periodicPayment * Number{n};
            BEAST_EXPECTS(
                computed <= upperBound,
                "n=" + std::to_string(n) + ": payment*n=" + to_string(upperBound) +
                    ", principal=" + to_string(computed));
        }
    }

    // Regression: `computeTheoreticalLoanState` must produce a non-negative
    // `interestDue` for any non-negative rate. Pre-fix, near-zero rates
    // produced a negative `interestDue` because `(1+r)^n - 1` lost most of
    // its precision to cancellation.
    void
    testComputeTheoreticalLoanStateNearZeroRate()
    {
        testcase("computeTheoreticalLoanState: non-negative interestDue at near-zero rate");
        using namespace jtx;
        using namespace xrpl::detail;
        Env const env{*this};
        auto const& rules = env.current()->rules();

        auto const periodicRate = loanPeriodicRate(TenthBips32{1}, 600);
        auto const periodicPayment = loanPeriodicPayment(rules, 100, periodicRate, 3);

        auto const state =
            computeTheoreticalLoanState(rules, periodicPayment, periodicRate, 2, TenthBips32{0});

        BEAST_EXPECT(state.principalOutstanding <= state.valueOutstanding);
        BEAST_EXPECT(state.interestDue >= 0);
        BEAST_EXPECT(state.managementFeeDue == 0);
    }

    // Direct gating proof: at near-zero rate, `computePaymentFactor` must
    // return different values with `fixCleanup3_2_0` disabled vs enabled.
    // The enabled path agrees with an independent polynomial reference;
    // the disabled path diverges by a measurable amount due to the
    // catastrophic cancellation in `(1+r)^n - 1`.
    void
    testComputePaymentFactorNearZeroRate()
    {
        testcase("computePaymentFactor: near-zero rate, amendment disabled vs enabled");
        using namespace jtx;
        using namespace xrpl::detail;

        Number const r = loanPeriodicRate(TenthBips32{1}, 600);
        std::uint32_t const n = 3;

        // Independent reference: expand F(r,3) = r*(1+r)^3/((1+r)^3-1)
        // algebraically for n=3, dividing numerator and denominator by r:
        //   F(r,3) = (1 + 3r + 3r^2 + r^3) / (3 + 3r + r^2)
        // No power(), no binomial series — pure polynomial arithmetic in
        // Number.
        Number const reference = (1 + 3 * r + 3 * r * r + r * r * r) / (3 + 3 * r + r * r);

        // Pre-fix: closed form power(1+r, n) - 1 suffers catastrophic
        // cancellation when r*n ~ 5.7e-10.
        Env const envBug{*this, testableAmendments() - fixCleanup3_2_0};
        Number const buggyFactor = computePaymentFactor(envBug.current()->rules(), r, n);

        // Post-fix: hybrid binomial path avoids cancellation.
        Env const envFix{*this};
        Number const correctFactor = computePaymentFactor(envFix.current()->rules(), r, n);

        // The amendment must change the computed factor in this regime.
        BEAST_EXPECT(buggyFactor != correctFactor);

        // The fixed factor must agree with the polynomial reference to
        // within a few ULPs of Number's 19-digit precision.
        BEAST_EXPECT(abs(correctFactor - reference) < Number(1, -15));

        // The buggy factor must diverge from the reference by a measurable
        // amount — empirically ~1e-10 in this regime.
        BEAST_EXPECT(abs(buggyFactor - reference) > Number(1, -12));
    }

    // Under fixLendingProtocolV1_2 computePaymentFactor uses the exact function.
    // Without it the factor is what the hybrid evaluator gives.
    void
    testComputePaymentFactorGating()
    {
        testcase("computePaymentFactor: fixLendingProtocolV1_2 selects the exact factor");
        using namespace jtx;
        using namespace xrpl::detail;

        // A 16-digit loan, a payment a minute: the closed form keeps about 10 digits.
        Number const r = loanPeriodicRate(TenthBips32{60}, 60);
        std::uint32_t const n = 30;

        Env const envOld{*this, testableAmendments() - fixLendingProtocolV1_2};
        Env const envNew{*this};
        auto const& rulesOld = envOld.current()->rules();
        auto const& rulesNew = envNew.current()->rules();

        auto const factorOf = [&r](Number const& powerMinusOne) {
            return (r * (1 + powerMinusOne)) / powerMinusOne;
        };
        BEAST_EXPECT(
            computePaymentFactor(rulesOld, r, n) == factorOf(computePowerMinusOneHybrid(r, n)));
        BEAST_EXPECT(
            computePaymentFactor(rulesNew, r, n) == factorOf(computePowerMinusOneExact(r, n)));
        // The two differ for this loan: the old factor lost digits.
        BEAST_EXPECT(computePowerMinusOneHybrid(r, n) != computePowerMinusOneExact(r, n));
        // Round trip of the loan used by the loanPeriodicPayment tests.
        {
            Number const rate = loanPeriodicRate(TenthBips32(100'000), 30 * 24 * 60 * 60);
            Number const payment = loanPeriodicPayment(rulesNew, 1'000, rate, 3);
            BEAST_EXPECT((payment == Number{3895690663961232646, -16}));
            Number const principal = loanPrincipalFromPeriodicPayment(rulesNew, payment, rate, 3);
            BEAST_EXPECT(principal == 1'000);
            BEAST_EXPECT(
                loanPrincipalFromPeriodicPayment(
                    rulesNew, Number{3895690663961232646, -16}, rate, 3) == 1'000);
        }
        // The old factor is also unchanged for a loan without cancellation.
        Number const r2 = loanPeriodicRate(TenthBips32{5'000}, 30 * 24 * 3600);
        BEAST_EXPECT(
            computePaymentFactor(rulesOld, r2, 12) ==
            (r2 * (1 + computePowerMinusOneHybrid(r2, 12))) / computePowerMinusOneHybrid(r2, 12));
    }

    // The principal part of a payment may not exceed the value part minus the
    // fee part, so the interest part is never negative. The cap is in
    // computeScheduledPaymentComponents (fixLendingProtocolV1_2). A loan whose
    // principal is ahead of its schedule by more than the interest of one
    // period has a target principal step larger than the instalment.
    void
    testComputePaymentComponentsPrincipalCap()
    {
        testcase("computePaymentComponents: principal part is capped by the instalment");
        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        auto const& rules = env.current()->rules();
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];

        // 100,000 at 5% a year, 12 payments 30 days apart: about 400 of
        // interest in the first instalment.
        TenthBips16 const noFee{0};
        std::uint32_t const total = 12;
        Number const rate = loanPeriodicRate(TenthBips32{5'000}, 30 * 24 * 60 * 60);
        auto const props =
            computeLoanProperties(rules, asset.raw(), Number{100'000}, rate, total, noFee, 0);
        Number const instalment =
            roundPeriodicPayment(asset.raw(), props.periodicPayment, props.loanScale);

        auto const split = [&](Number const& behind) {
            return computePaymentComponents(
                rules,
                asset.raw(),
                props.loanScale,
                props.loanState.valueOutstanding + behind,
                props.loanState.principalOutstanding + behind,
                props.loanState.managementFeeDue,
                props.periodicPayment,
                rate,
                total,
                noFee);
        };

        // On schedule the principal part is below the instalment: the cap
        // does not apply and the interest part is positive.
        auto const onSchedule = split(Number{});
        BEAST_EXPECT(onSchedule.trackedValueDelta == instalment);
        BEAST_EXPECT(onSchedule.trackedPrincipalDelta > 0);
        BEAST_EXPECT(onSchedule.trackedPrincipalDelta < instalment);
        BEAST_EXPECT(onSchedule.trackedInterestPart() > 0);

        // Ahead of the schedule by 1,000: the principal step to the target is
        // the instalment plus 1,000 minus the interest, which exceeds the
        // instalment, so the part is capped. The payment takes exactly the
        // instalment off the total value and no part is negative.
        Number const behind{1'000};
        auto const capped = split(behind);
        BEAST_EXPECT(capped.trackedValueDelta == instalment);
        BEAST_EXPECT(capped.trackedPrincipalDelta == instalment - capped.trackedManagementFeeDelta);
        BEAST_EXPECT(capped.trackedInterestPart() == 0);
        BEAST_EXPECT(capped.trackedManagementFeeDelta >= 0);
    }

    // Without fixCleanup3_2_0 the factor is the original one, whatever
    // fixLendingProtocolV1_2 says.
    void
    testComputePaymentFactorWithoutCleanup320()
    {
        testcase(
            "computePaymentFactor: fixLendingProtocolV1_2 does not change the pre-3_2_0 factor");
        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this, testableAmendments() - fixCleanup3_2_0};
        auto const& rules = env.current()->rules();
        BEAST_EXPECT(!rules.enabled(fixCleanup3_2_0));
        BEAST_EXPECT(rules.enabled(fixLendingProtocolV1_2));
        for (auto const& [rate, total] : {
                 std::pair{loanPeriodicRate(TenthBips32{60}, 60), 30U},
                 std::pair{loanPeriodicRate(TenthBips32{5'000}, 30 * 24 * 3600), 12U},
                 std::pair{loanPeriodicRate(TenthBips32{1}, 86'400), 3'650U},
             })
        {
            Number const raised = power(1 + rate, total);
            BEAST_EXPECT(
                computePaymentFactor(rules, rate, total) == (rate * raised) / (raised - 1));
        }
        BEAST_EXPECT((computePaymentFactor(rules, Number{}, 4) == Number{25, -2}));
        BEAST_EXPECT(computePaymentFactor(rules, Number{5, -2}, 0) == 0);
    }

    // ---- schedule sweep under the exact factor ----

    // A fixed seed, so the loans of the sweep are the same on every platform.
    struct SweepRandom
    {
        beast::XorShiftEngine engine{20'260'911};

        std::uint64_t
        below(std::uint64_t n)
        {
            return engine() % n;
        }

        // An integer in [lo, hi] with a uniform bit length.
        std::uint64_t
        logUniform(std::uint64_t lo, std::uint64_t hi)
        {
            auto const bits = static_cast<std::uint64_t>(std::bit_width(hi) - std::bit_width(lo));
            std::uint64_t const base = lo << below(bits + 1);
            return std::min(hi, base + below(base));
        }
    };

    struct SweepLoan
    {
        Number principal;
        TenthBips32 interestRate;
        std::uint32_t paymentInterval = 0;
        std::uint32_t paymentTotal = 0;
        TenthBips16 managementFeeRate{0};
        std::int32_t minimumScale = 0;
    };

    // Creates the loan under createRules and runs it to its end with
    // computePaymentComponents under payRules. Every payment has non-negative
    // parts that fit the loan and the rounded PeriodicPayment, and the loan
    // takes exactly PaymentTotal payments. Returns false if LoanSet would not
    // accept the loan.
    bool
    runSweepLoan(
        SweepLoan const& l,
        Rules const& createRules,
        Rules const& payRules,
        Asset const& asset,
        beast::Journal j)
    {
        using namespace xrpl::detail;

        Number const rate = loanPeriodicRate(l.interestRate, l.paymentInterval);
        auto const props = computeLoanProperties(
            createRules,
            asset,
            l.principal,
            rate,
            l.paymentTotal,
            l.managementFeeRate,
            l.minimumScale);
        bool const expectInterest = l.interestRate != TenthBips32{0};
        if (props.periodicPayment <= beast::kZero ||
            checkLoanGuards(asset, l.principal, expectInterest, l.paymentTotal, props, j) !=
                tesSUCCESS)
            return false;

        std::ostringstream label;
        label << "principal " << l.principal << " rate " << l.interestRate.value() << " interval "
              << l.paymentInterval << " total " << l.paymentTotal << " fee "
              << l.managementFeeRate.value() << " scale " << props.loanScale;

        Number const rounded = roundPeriodicPayment(asset, props.periodicPayment, props.loanScale);
        Number value = props.loanState.valueOutstanding;
        Number principal = props.loanState.principalOutstanding;
        Number fee = props.loanState.managementFeeDue;
        for (std::uint32_t k = 0; k < l.paymentTotal; ++k)
        {
            std::uint32_t const remaining = l.paymentTotal - k;
            auto const c = computePaymentComponents(
                payRules,
                asset,
                props.loanScale,
                value,
                principal,
                fee,
                props.periodicPayment,
                rate,
                remaining,
                l.managementFeeRate);

            bool const ok = c.trackedPrincipalDelta >= beast::kZero &&
                c.trackedPrincipalDelta <= principal &&
                c.trackedManagementFeeDelta >= beast::kZero && c.trackedManagementFeeDelta <= fee &&
                c.trackedInterestPart() >= beast::kZero && c.trackedValueDelta > beast::kZero &&
                c.trackedValueDelta <= value &&
                (remaining == 1 || c.trackedValueDelta <= rounded) &&
                (remaining == 1) == (c.specialCase == PaymentSpecialCase::Final);
            if (!ok)
            {
                log << label.str() << ": payment " << k + 1 << " value " << c.trackedValueDelta
                    << " principal " << c.trackedPrincipalDelta << " fee "
                    << c.trackedManagementFeeDelta << " interest " << c.trackedInterestPart()
                    << " of value " << value << " principal " << principal << " fee " << fee
                    << std::endl;
                fail(label.str());
                return true;
            }

            value -= c.trackedValueDelta;
            principal -= c.trackedPrincipalDelta;
            fee -= c.trackedManagementFeeDelta;
            // Not paid off before the last payment.
            if (remaining > 1 && value <= beast::kZero)
            {
                log << label.str() << ": paid off after " << k + 1 << std::endl;
                fail(label.str());
                return true;
            }
            // Principal left while payments are: LoanPay refuses a loan with no principal.
            if (remaining > 1 && principal <= beast::kZero)
            {
                log << label.str() << ": no principal left after " << k + 1 << std::endl;
                fail(label.str());
                return true;
            }
        }
        if (value != beast::kZero || principal != beast::kZero || fee != beast::kZero)
        {
            log << label.str() << ": left " << value << " " << principal << " " << fee << std::endl;
            fail(label.str());
        }
        pass();
        return true;
    }

    // Random loans, and the 16-digit loans below, run to the end under
    // fixLendingProtocolV1_2: created under it, and created without it (stored
    // PeriodicPayment and value from the old factor) and paid under it.
    void
    testScheduleSweep()
    {
        testcase("Schedule sweep: every payment under the exact factor is valid");
        using namespace jtx;

        Env const envOld{*this, testableAmendments() - fixLendingProtocolV1_2};
        Env const envNew{*this};
        Rules const& rulesOld = envOld.current()->rules();
        Rules const& rulesNew = envNew.current()->rules();
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];

        std::vector<SweepLoan> loans{
            // 16 digits, 30 payments a minute apart.
            {
                .principal = Number{519'846'137'986LL, -2},
                .interestRate = TenthBips32{60},
                .paymentInterval = 60,
                .paymentTotal = 30,
                .managementFeeRate = TenthBips16{0},
                .minimumScale = -2,
            },
            {
                .principal = Number{519'846'137'986LL, -2},
                .interestRate = TenthBips32{6},
                .paymentInterval = 60,
                .paymentTotal = 30,
                .managementFeeRate = TenthBips16{1'000},
                .minimumScale = -2,
            },
            // The yield theft loan.
            {
                .principal = Number{1'000'000},
                .interestRate = TenthBips32{1},
                .paymentInterval = 86'400,
                .paymentTotal = 3'650,
                .managementFeeRate = TenthBips16{100},
                .minimumScale = 0,
            },
            // Fastest accrual, a short loan.
            {
                .principal = Number{1'000'000},
                .interestRate = TenthBips32{100'000},
                .paymentInterval = 60,
                .paymentTotal = 500,
                .managementFeeRate = TenthBips16{10'000},
                .minimumScale = -4,
            },
        };
        SweepRandom rnd;
        constexpr std::size_t kRandomLoans = 120;
        constexpr std::uint32_t kMaxPayments = 1'500;
        while (loans.size() < kRandomLoans + 4)
        {
            // principal = digits * 10^exp with 1 to 16 digits, up to 1e13.
            int const digits = 1 + static_cast<int>(rnd.below(16));
            std::uint64_t limit = 1;
            for (int i = 0; i < digits; ++i)
                limit *= 10;
            auto const mantissa = static_cast<std::int64_t>(1 + rnd.below(limit));
            int const exp = static_cast<int>(rnd.below(15)) - digits;
            auto const total = static_cast<std::uint32_t>(rnd.logUniform(2, kMaxPayments));
            auto const interval = static_cast<std::uint32_t>(rnd.logUniform(60, 400 * 86'400));
            if (std::uint64_t{interval} * total > 4'000'000'000ULL)
                continue;
            loans.push_back({
                .principal = Number{mantissa, exp},
                .interestRate = TenthBips32{static_cast<std::uint32_t>(rnd.logUniform(1, 100'000))},
                .paymentInterval = interval,
                .paymentTotal = total,
                .managementFeeRate = TenthBips16{static_cast<std::uint16_t>(rnd.below(4) * 1'000)},
                .minimumScale = -static_cast<std::int32_t>(rnd.below(10)),
            });
        }

        // Dust loans at scale 0 whose rounded PeriodicPayment is 1 unit, so every instalment is
        // one unit and the management fee is a whole unit or two of the value.
        constexpr std::size_t kDustLoans = 60;
        std::size_t dust = 0;
        while (dust < kDustLoans)
        {
            auto const total = static_cast<std::uint32_t>(2 + rnd.below(39));
            Number const principal{static_cast<std::int64_t>(1 + rnd.below(total))};
            std::uint32_t const interval = 365 * 86'400;
            TenthBips32 const interestRate{static_cast<std::uint32_t>(rnd.logUniform(1, 100'000))};
            TenthBips16 const managementFeeRate{
                static_cast<std::uint16_t>((1 + rnd.below(10)) * 1'000)};
            Number const rate = loanPeriodicRate(interestRate, interval);
            auto const props = computeLoanProperties(
                rulesNew, asset.raw(), principal, rate, total, managementFeeRate, 0);
            if (props.loanScale != 0 ||
                roundPeriodicPayment(asset.raw(), props.periodicPayment, 0) != Number{1})
                continue;
            loans.push_back({
                .principal = principal,
                .interestRate = interestRate,
                .paymentInterval = interval,
                .paymentTotal = total,
                .managementFeeRate = managementFeeRate,
                .minimumScale = 0,
            });
            ++dust;
        }

        auto const start = std::chrono::steady_clock::now();
        std::size_t accepted = 0;
        std::size_t payments = 0;
        for (auto const& l : loans)
        {
            if (runSweepLoan(l, rulesNew, rulesNew, asset.raw(), envNew.journal))
            {
                ++accepted;
                payments += l.paymentTotal;
            }
            if (runSweepLoan(l, rulesOld, rulesNew, asset.raw(), envOld.journal))
                payments += l.paymentTotal;
        }
        auto const elapsed = std::chrono::steady_clock::now() - start;
        log << accepted << " of " << loans.size() << " loans accepted, " << payments
            << " payments, "
            << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms"
            << std::endl;
        BEAST_EXPECT(accepted > loans.size() / 2);
    }

    // The periodic payment of a zero-interest loan is principal / PaymentTotal
    // rounded to 19 digits, and the loan's value used to be that payment times
    // PaymentTotal. For a principal that needs all 19 digits the product can
    // land a unit above or below the principal.
    //
    // Pre-fixLendingProtocolV1_2: a value above the principal fails Guard 1a of
    // checkLoanGuards with tecINTERNAL, and a value below it passes every
    // guard with negative interest.
    // Post-fixLendingProtocolV1_2: the value is the principal, and every loan the
    // guards accept is repaid in exactly PaymentTotal payments.
    void
    testZeroRateLoanValueIsPrincipal()
    {
        testcase("computeLoanProperties: a zero-interest loan is worth its principal");
        using namespace jtx;

        Env const envOld{*this, testableAmendments() - fixLendingProtocolV1_2};
        Env const envNew{*this};
        Rules const& rulesOld = envOld.current()->rules();
        Rules const& rulesNew = envNew.current()->rules();
        Account const issuer{"issuer"};
        Asset const mpt{MPTIssue{makeMptID(1, issuer.id())}};
        Asset const xrp{xrpIssue()};
        Asset const iou{issuer["USD"].issue()};
        Number const noRate{0};
        TenthBips16 const feeRate{1'000};

        auto const guards = [&](Asset const& asset,
                                Number const& principal,
                                std::uint32_t total,
                                LoanProperties const& props,
                                beast::Journal j) {
            return checkLoanGuards(asset, principal, false, total, props, j);
        };

        // The two reported loans, without the amendment.
        {
            Number const principal{907'570'483'007'799'151LL};
            auto const props =
                computeLoanProperties(rulesOld, mpt, principal, noRate, 97, feeRate, 0);
            BEAST_EXPECT(props.loanState.valueOutstanding == principal + 1);
            BEAST_EXPECT(guards(mpt, principal, 97, props, envOld.journal) == tecINTERNAL);
        }
        {
            Number const principal{3'540'366'499'464'081'913LL};
            auto const props =
                computeLoanProperties(rulesOld, mpt, principal, noRate, 30, TenthBips16{0}, 0);
            BEAST_EXPECT(props.loanState.valueOutstanding == principal - 1);
            BEAST_EXPECT(props.loanState.interestDue == Number{-1});
            BEAST_EXPECT(guards(mpt, principal, 30, props, envOld.journal) == tesSUCCESS);
        }

        // With the amendment: the smallest and largest amounts of each asset,
        // mantissas on both sides of a power of ten, and random ones.
        struct Row
        {
            Asset asset;
            Number principal;
            std::int32_t minimumScale = 0;
        };
        std::vector<Row> rows{
            {.asset = mpt, .principal = Number{907'570'483'007'799'151LL}},
            {.asset = mpt, .principal = Number{3'540'366'499'464'081'913LL}},
            {.asset = mpt, .principal = Number{1}},
            {.asset = mpt, .principal = Number{10}},
            {.asset = mpt, .principal = Number{999'999'999'999'999'999LL}},
            {.asset = mpt, .principal = Number{1'000'000'000'000'000'000LL}},
            {.asset = mpt, .principal = Number{1'000'000'000'000'000'001LL}},
            {.asset = mpt, .principal = Number{9'223'372'036'854'775'800LL}},
            {.asset = mpt, .principal = Number{9'223'372'036'854'775'806LL}},
            {.asset = mpt, .principal = Number{9'223'372'036'854'775'807LL}},
            {.asset = xrp, .principal = Number{1}},
            {.asset = xrp, .principal = Number{99'999'999'999'999'999LL}},
            {.asset = xrp, .principal = Number{100'000'000'000'000'000LL}},
            {.asset = iou, .principal = Number{1, -6}, .minimumScale = -6},
            {.asset = iou, .principal = Number{9'999'999'999'999'999LL, -6}, .minimumScale = -6},
            {.asset = iou, .principal = Number{1'000'000'000'000'001LL, -6}, .minimumScale = -6},
            {.asset = iou, .principal = Number{9'999'999'999'999'999LL, 80}, .minimumScale = -6},
        };
        SweepRandom rnd;
        constexpr std::size_t kRandomPrincipals = 400;
        constexpr std::uint64_t kMaxMpt = 9'223'372'036'854'775'807ULL;
        for (std::size_t i = 0; i < kRandomPrincipals; ++i)
        {
            rows.push_back({
                .asset = mpt,
                .principal = Number{static_cast<std::int64_t>(rnd.logUniform(1, kMaxMpt))},
            });
        }

        std::size_t accepted = 0;
        std::size_t refused = 0;
        for (auto const& row : rows)
        {
            for (std::uint32_t const total : {1U, 2U, 3U, 7U, 30U, 97U, 1'000U, 1'500U})
            {
                std::ostringstream label;
                label << "principal " << row.principal << " total " << total;

                auto const props = computeLoanProperties(
                    rulesNew, row.asset, row.principal, noRate, total, feeRate, row.minimumScale);
                BEAST_EXPECTS(props.loanState.valueOutstanding == row.principal, label.str());
                BEAST_EXPECTS(props.loanState.principalOutstanding == row.principal, label.str());
                BEAST_EXPECTS(props.loanState.interestDue == beast::kZero, label.str());
                BEAST_EXPECTS(props.loanState.managementFeeDue == beast::kZero, label.str());

                // A principal too small to split over the payments is still
                // refused, with a result that names the cause.
                TER const result = guards(row.asset, row.principal, total, props, envNew.journal);
                BEAST_EXPECTS(result == tesSUCCESS || result == tecPRECISION_LOSS, label.str());

                SweepLoan const loan{
                    .principal = row.principal,
                    .interestRate = TenthBips32{0},
                    .paymentInterval = 60,
                    .paymentTotal = total,
                    .managementFeeRate = feeRate,
                    .minimumScale = row.minimumScale,
                };
                bool const ran = runSweepLoan(loan, rulesNew, rulesNew, row.asset, envNew.journal);
                BEAST_EXPECTS(ran == (result == tesSUCCESS), label.str());
                ++(ran ? accepted : refused);
            }
        }
        log << accepted << " zero-interest loans accepted, " << refused << " refused" << std::endl;
        BEAST_EXPECT(accepted > refused);
    }

    void
    testComputeOverpaymentComponents()
    {
        testcase("computeOverpaymentComponents");
        using namespace jtx;
        using namespace xrpl::detail;

        Account const issuer{"issuer"};
        PrettyAsset const iou = issuer["IOU"];
        int32_t const loanScale = 1;
        auto const overpayment = Number{1'000};
        auto const overpaymentInterestRate = TenthBips32{10'000};  // 10%
        auto const overpaymentFeeRate = TenthBips32{50'000};       // 50%
        auto const managementFeeRate = TenthBips16{10'000};        // 10%

        auto const expectedOverpaymentFee = Number{500};            // 50% of 1,000
        auto const expectedOverpaymentInterestGross = Number{100};  // 10% of 1,000
        auto const expectedOverpaymentInterestNet = Number{90};     // 100 - 10% of 100
        auto const expectedOverpaymentManagementFee = Number{10};   // 10% of 100
        auto const expectedPrincipalPortion = Number{400};          // 1,000 - 100 - 500

        Env const env{*this};
        auto const components = xrpl::detail::computeOverpaymentComponents(
            env.current()->rules(),
            iou,
            loanScale,
            overpayment,
            overpaymentInterestRate,
            overpaymentFeeRate,
            managementFeeRate);

        BEAST_EXPECT(components.untrackedManagementFee == expectedOverpaymentFee);

        BEAST_EXPECT(components.untrackedInterest == expectedOverpaymentInterestNet);

        BEAST_EXPECT(components.trackedInterestPart() == expectedOverpaymentInterestNet);

        BEAST_EXPECT(components.trackedManagementFeeDelta == expectedOverpaymentManagementFee);
        BEAST_EXPECT(components.trackedPrincipalDelta == expectedPrincipalPortion);
        BEAST_EXPECT(
            components.trackedManagementFeeDelta + components.untrackedInterest ==
            expectedOverpaymentInterestGross);

        BEAST_EXPECT(
            components.trackedManagementFeeDelta + components.untrackedInterest +
                components.trackedPrincipalDelta + components.untrackedManagementFee ==
            overpayment);
    }

    void
    testComputeInterestAndFeeParts()
    {
        using namespace jtx;
        using namespace xrpl::detail;

        struct TestCase
        {
            std::string name;
            Number interest;
            TenthBips16 managementFeeRate;
            Number expectedInterestPart;
            Number expectedFeePart;
        };

        Env const env{*this};
        auto const& rules = env.current()->rules();
        Account const issuer{"issuer"};
        PrettyAsset const iou = issuer["IOU"];
        std::int32_t const loanScale = 1;

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero interest",
                .interest = Number{0},
                .managementFeeRate = TenthBips16{10'000},
                .expectedInterestPart = Number{0},
                .expectedFeePart = Number{0},
            },
            {
                .name = "Zero fee rate",
                .interest = Number{1'000},
                .managementFeeRate = TenthBips16{0},
                .expectedInterestPart = Number{1'000},
                .expectedFeePart = Number{0},
            },
            {
                .name = "10% fee rate",
                .interest = Number{1'000},
                .managementFeeRate = TenthBips16{10'000},
                .expectedInterestPart = Number{900},
                .expectedFeePart = Number{100},
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("computeInterestAndFeeParts: " + tc.name);

            auto const [computedInterestPart, computedFeePart] = computeInterestAndFeeParts(
                rules, iou, tc.interest, tc.managementFeeRate, loanScale);
            BEAST_EXPECTS(
                computedInterestPart == tc.expectedInterestPart,
                "Interest part mismatch: expected " + to_string(tc.expectedInterestPart) +
                    ", got " + to_string(computedInterestPart));
            BEAST_EXPECTS(
                computedFeePart == tc.expectedFeePart,
                "Fee part mismatch: expected " + to_string(tc.expectedFeePart) + ", got " +
                    to_string(computedFeePart));
        }
    }

    void
    testComputeManagementFee()
    {
        using namespace jtx;

        struct TestCase
        {
            std::string name;
            bool fixEnabled;
            Number value;
            TenthBips32 rate;
            std::int32_t scale;
            Number expected;
        };

        Account const issuer{"issuer"};
        PrettyAsset const iou = issuer["IOU"];

        // 9225000000.10005 * 9999 / 100000 = 9224077500.100039995 / 10
        //   = 922407750.0100039995. The exact product has 19 digits, one more
        // than Number holds. Without the amendment it is rounded up to ...004
        // before the fee is rounded down.
        Number const interest{922'500'000'010'005LL, -5};
        auto const testCases = std::vector<TestCase>{
            {
                .name = "19-digit product, fix on",
                .fixEnabled = true,
                .value = interest,
                .rate = TenthBips32{9'999},
                .scale = -6,
                .expected = Number{922'407'750'010'003LL, -6},
            },
            {
                .name = "19-digit product, fix off",
                .fixEnabled = false,
                .value = interest,
                .rate = TenthBips32{9'999},
                .scale = -6,
                .expected = Number{922'407'750'010'004LL, -6},
            },
            {
                .name = "zero value, fix on",
                .fixEnabled = true,
                .value = Number{0},
                .rate = TenthBips32{9'999},
                .scale = -6,
                .expected = Number{0},
            },
            {
                .name = "zero value, fix off",
                .fixEnabled = false,
                .value = Number{0},
                .rate = TenthBips32{9'999},
                .scale = -6,
                .expected = Number{0},
            },
            {
                .name = "scale coarser than value, fix on",
                .fixEnabled = true,
                .value = Number{199},
                .rate = TenthBips32{10'000},
                .scale = 1,
                .expected = Number{10},
            },
            {
                .name = "scale coarser than value, fix off",
                .fixEnabled = false,
                .value = Number{199},
                .rate = TenthBips32{10'000},
                .scale = 1,
                .expected = Number{10},
            },
            {
                .name = "fee below one unit, fix on",
                .fixEnabled = true,
                .value = Number{9},
                .rate = TenthBips32{10'000},
                .scale = 0,
                .expected = Number{0},
            },
            {
                .name = "fee below one unit, fix off",
                .fixEnabled = false,
                .value = Number{9},
                .rate = TenthBips32{10'000},
                .scale = 0,
                .expected = Number{0},
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("computeManagementFee: " + tc.name);

            Env const env{
                *this,
                tc.fixEnabled ? testableAmendments()
                              : testableAmendments() - fixLendingProtocolV1_2};
            auto const fee =
                computeManagementFee(env.current()->rules(), iou, tc.value, tc.rate, tc.scale);
            BEAST_EXPECTS(
                fee == tc.expected,
                "expected " + to_string(tc.expected) + ", got " + to_string(fee));
        }
    }

    void
    testLoanLatePaymentInterest()
    {
        using namespace jtx;
        using namespace xrpl::detail;
        struct TestCase
        {
            std::string name;
            Number principalOutstanding;
            TenthBips32 lateInterestRate;
            NetClock::time_point parentCloseTime;
            std::uint32_t nextPaymentDueDate;
            Number expectedLateInterest;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "On-time payment",
                .principalOutstanding = Number{1'000},
                .lateInterestRate = TenthBips32{10'000},  // 10%
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .nextPaymentDueDate = 3'000,
                .expectedLateInterest = Number{0},
            },
            {
                .name = "Early payment",
                .principalOutstanding = Number{1'000},
                .lateInterestRate = TenthBips32{10'000},  // 10%
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .nextPaymentDueDate = 4'000,
                .expectedLateInterest = Number{0},
            },
            {
                .name = "No principal outstanding",
                .principalOutstanding = Number{0},
                .lateInterestRate = TenthBips32{10'000},  // 10%
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .nextPaymentDueDate = 2'000,
                .expectedLateInterest = Number{0},
            },
            {
                .name = "No late interest rate",
                .principalOutstanding = Number{1'000},
                .lateInterestRate = TenthBips32{0},  // 0%
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .nextPaymentDueDate = 2'000,
                .expectedLateInterest = Number{0},
            },
            {
                .name = "Late payment",
                .principalOutstanding = Number{1'000},
                .lateInterestRate = TenthBips32{100'000},  // 100%
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .nextPaymentDueDate = 2'000,
                .expectedLateInterest = Number{317097919837645865, -19},  // from calc
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("loanLatePaymentInterest: " + tc.name);

            auto const computedLateInterest = loanLatePaymentInterest(
                tc.principalOutstanding,
                tc.lateInterestRate,
                tc.parentCloseTime,
                tc.nextPaymentDueDate);
            BEAST_EXPECTS(
                computedLateInterest == tc.expectedLateInterest,
                "Late interest mismatch: expected " + to_string(tc.expectedLateInterest) +
                    ", got " + to_string(computedLateInterest));
        }
    }

    void
    testLoanAccruedInterest()
    {
        using namespace jtx;
        using namespace xrpl::detail;
        struct TestCase
        {
            std::string name;
            Number principalOutstanding;
            Number periodicRate;
            NetClock::time_point parentCloseTime;
            std::uint32_t startDate;
            std::uint32_t prevPaymentDate;
            std::uint32_t paymentInterval;
            Number expectedAccruedInterest;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero principal outstanding",
                .principalOutstanding = Number{0},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .startDate = 2'000,
                .prevPaymentDate = 2'500,
                .paymentInterval = 30 * 24 * 60 * 60,
                .expectedAccruedInterest = Number{0},
            },
            {
                .name = "Before start date",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{1'000}},
                .startDate = 2'000,
                .prevPaymentDate = 1'500,
                .paymentInterval = 30 * 24 * 60 * 60,
                .expectedAccruedInterest = Number{0},
            },
            {
                .name = "Zero periodic rate",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{0},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .startDate = 2'000,
                .prevPaymentDate = 2'500,
                .paymentInterval = 30 * 24 * 60 * 60,
                .expectedAccruedInterest = Number{0},
            },
            {
                .name = "Zero payment interval",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .startDate = 2'000,
                .prevPaymentDate = 2'500,
                .paymentInterval = 0,
                .expectedAccruedInterest = Number{0},
            },
            {
                .name = "Standard case",
                .principalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .startDate = 1'000,
                .prevPaymentDate = 2'000,
                .paymentInterval = 30 * 24 * 60 * 60,
                .expectedAccruedInterest = Number{1929012345679012346, -20},  // from calc
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("loanAccruedInterest: " + tc.name);

            auto const computedAccruedInterest = loanAccruedInterest(
                tc.principalOutstanding,
                tc.periodicRate,
                tc.parentCloseTime,
                tc.startDate,
                tc.prevPaymentDate,
                tc.paymentInterval);
            BEAST_EXPECTS(
                computedAccruedInterest == tc.expectedAccruedInterest,
                "Accrued interest mismatch: expected " + to_string(tc.expectedAccruedInterest) +
                    ", got " + to_string(computedAccruedInterest));
        }
    }

    // This test overlaps with testLoanAccruedInterest, the test cases only
    // exercise the computeFullPaymentInterest parts unique to it.
    void
    testComputeFullPaymentInterest()
    {
        using namespace jtx;
        using namespace xrpl::detail;

        struct TestCase
        {
            std::string name;
            Number rawPrincipalOutstanding;
            Number periodicRate;
            NetClock::time_point parentCloseTime;
            std::uint32_t paymentInterval;
            std::uint32_t prevPaymentDate;
            std::uint32_t startDate;
            TenthBips32 closeInterestRate;
            Number expectedFullPaymentInterest;
            // With fixLendingProtocolV1_2 every step rounds down.
            Number expectedFullPaymentInterestFixed;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero principal outstanding",
                .rawPrincipalOutstanding = Number{0},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .paymentInterval = 30 * 24 * 60 * 60,
                .prevPaymentDate = 2'000,
                .startDate = 1'000,
                .closeInterestRate = TenthBips32{10'000},
                .expectedFullPaymentInterest = Number{0},
                .expectedFullPaymentInterestFixed = Number{0},
            },
            {
                .name = "Zero close interest rate",
                .rawPrincipalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .paymentInterval = 30 * 24 * 60 * 60,
                .prevPaymentDate = 2'000,
                .startDate = 1'000,
                .closeInterestRate = TenthBips32{0},
                .expectedFullPaymentInterest = Number{1929012345679012346, -20},  // from calc
                .expectedFullPaymentInterestFixed = Number{1929012345679012345, -20},
            },
            {
                .name = "Standard case",
                .rawPrincipalOutstanding = Number{1'000},
                .periodicRate = Number{5, -2},
                .parentCloseTime = NetClock::time_point{NetClock::duration{3'000}},
                .paymentInterval = 30 * 24 * 60 * 60,
                .prevPaymentDate = 2'000,
                .startDate = 1'000,
                .closeInterestRate = TenthBips32{10'000},
                .expectedFullPaymentInterest = Number{1000192901234567901, -16},  // from calc
                .expectedFullPaymentInterestFixed = Number{1000192901234567901, -16},
            },
        };

        for (auto const& tc : testCases)
        {
            for (bool const fixEnabled : {false, true})
            {
                testcase << "computeFullPaymentInterest: " << tc.name << ", fix "
                         << (fixEnabled ? "on" : "off");

                Env const env{
                    *this,
                    fixEnabled ? testableAmendments()
                               : testableAmendments() - fixLendingProtocolV1_2};
                Number const expected = fixEnabled ? tc.expectedFullPaymentInterestFixed
                                                   : tc.expectedFullPaymentInterest;
                auto const computedFullPaymentInterest = computeFullPaymentInterest(
                    env.current()->rules(),
                    tc.rawPrincipalOutstanding,
                    tc.periodicRate,
                    tc.parentCloseTime,
                    tc.paymentInterval,
                    tc.prevPaymentDate,
                    tc.startDate,
                    tc.closeInterestRate);
                BEAST_EXPECTS(
                    computedFullPaymentInterest == expected,
                    "Full payment interest mismatch: expected " + to_string(expected) + ", got " +
                        to_string(computedFullPaymentInterest));
            }
        }
    }

    // The full payment interest rounded to the loan scale. Each case has an exact value within a
    // few 19th digits of a whole unit N, so that ToNearest at 19 digits lands on N. Without the fix
    // the result is floor(N) = N. With it, every step rounds down and the result rounds up, so the
    // result is N either way: the computation never passes the exact value, so an exact unit is not
    // charged one unit more, and an excess below the 19th digit is not seen.
    void
    testComputeFullPaymentInterestRounding()
    {
        using namespace jtx;

        struct TestCase
        {
            std::string name;
            Number principal;
            Number periodicRate;
            std::uint32_t now;
            std::uint32_t lastPaymentDate;
            std::uint32_t paymentInterval;
            TenthBips32 closeRate;
            Number floorOfExact;
            // ToNearest lands on the unit above the exact value (else below).
            bool belowUnit;
        };

        // Prepayment penalty only (zero periodic rate):
        //   P = 1428571428571428571, rate = 77 tenth bips
        //   P * 77 = 109999999999999999967 (21 digits)
        //   P * 77 / 100000 = 1099999999999999.99967
        // ToNearest rounds the product to 1.1e20, so the penalty becomes
        // 1100000000000000. Rounding down gives 1099999999999999.999.
        // With P = 1428571428571428572, P * 77 / 100000 = 1100000000000000.00044: ToNearest gives
        // 1100000000000000, rounding up 1100000000000000.001.
        //
        // Accrued interest only (zero close rate):
        //   P = 1428571428571428571, periodic rate = 1, 77 seconds of 100000
        //   P * 1 * 77 / 100000 = 1099999999999999.99967, as above, and
        //   1100000000000000.00044 with P = 1428571428571428572.
        //
        // Sum of two exact terms (periodic rate = 1, 1 second of 1, close
        // rate = 1 tenth bip):
        //   P = 1000000000099996
        //   accrued = P = 1000000000099996
        //   penalty = P / 100000 = 10000000000.99996
        //   sum = 1000010000099996.99996 (21 digits)
        // ToNearest rounds the sum to 1000010000099997.000, rounding down gives
        // 1000010000099996.999. With P = 1000000000000004 the sum is 1000010000000004.00004:
        // ToNearest gives 1000010000000004.000, rounding up 1000010000000004.001.
        auto const testCases = std::vector<TestCase>{
            {
                .name = "penalty below a unit",
                .principal = Number{1'428'571'428'571'428'571LL, 0},
                .periodicRate = Number{},
                .now = 3'000,
                .lastPaymentDate = 2'000,
                .paymentInterval = 30 * 24 * 60 * 60,
                .closeRate = TenthBips32{77},
                .floorOfExact = Number{1'099'999'999'999'999LL, 0},
                .belowUnit = true,
            },
            {
                .name = "penalty above a unit",
                .principal = Number{1'428'571'428'571'428'572LL, 0},
                .periodicRate = Number{},
                .now = 3'000,
                .lastPaymentDate = 2'000,
                .paymentInterval = 30 * 24 * 60 * 60,
                .closeRate = TenthBips32{77},
                .floorOfExact = Number{1'100'000'000'000'000LL, 0},
                .belowUnit = false,
            },
            {
                .name = "accrued interest below a unit",
                .principal = Number{1'428'571'428'571'428'571LL, 0},
                .periodicRate = Number{1},
                .now = 1'077,
                .lastPaymentDate = 1'000,
                .paymentInterval = 100'000,
                .closeRate = TenthBips32{0},
                .floorOfExact = Number{1'099'999'999'999'999LL, 0},
                .belowUnit = true,
            },
            {
                .name = "accrued interest above a unit",
                .principal = Number{1'428'571'428'571'428'572LL, 0},
                .periodicRate = Number{1},
                .now = 1'077,
                .lastPaymentDate = 1'000,
                .paymentInterval = 100'000,
                .closeRate = TenthBips32{0},
                .floorOfExact = Number{1'100'000'000'000'000LL, 0},
                .belowUnit = false,
            },
            {
                .name = "sum of accrued interest and penalty below a unit",
                .principal = Number{1'000'000'000'099'996LL, 0},
                .periodicRate = Number{1},
                .now = 1'001,
                .lastPaymentDate = 1'000,
                .paymentInterval = 1,
                .closeRate = TenthBips32{1},
                .floorOfExact = Number{1'000'010'000'099'996LL, 0},
                .belowUnit = true,
            },
            {
                .name = "sum of accrued interest and penalty above a unit",
                .principal = Number{1'000'000'000'000'004LL, 0},
                .periodicRate = Number{1},
                .now = 1'001,
                .lastPaymentDate = 1'000,
                .paymentInterval = 1,
                .closeRate = TenthBips32{1},
                .floorOfExact = Number{1'000'010'000'000'004LL, 0},
                .belowUnit = false,
            },
        };

        Account const issuer{"issuer"};
        PrettyAsset const iou = issuer["IOU"];

        for (auto const& tc : testCases)
        {
            for (bool const fixEnabled : {false, true})
            {
                testcase << "computeFullPaymentInterest rounding: " << tc.name << ", fix "
                         << (fixEnabled ? "on" : "off");

                Env const env{
                    *this,
                    fixEnabled ? testableAmendments()
                               : testableAmendments() - fixLendingProtocolV1_2};
                auto const interest = computeFullPaymentInterest(
                    env.current()->rules(),
                    tc.principal,
                    tc.periodicRate,
                    NetClock::time_point{NetClock::duration{tc.now}},
                    tc.paymentInterval,
                    tc.lastPaymentDate,
                    0,
                    tc.closeRate);
                auto const rounded = roundToAsset(
                    iou.raw(),
                    interest,
                    0,
                    fixEnabled ? Number::RoundingMode::Upward : Number::RoundingMode::Downward);
                // Without the fix ToNearest lands on a unit that the floor keeps. With it the
                // steps round down to that unit or just below it, and the result rounds up to it.
                Number const expected = tc.belowUnit ? tc.floorOfExact + 1 : tc.floorOfExact;
                BEAST_EXPECTS(
                    rounded == expected,
                    "expected " + to_string(expected) + ", got " + to_string(rounded));
            }
        }
    }

    // tenthBipsOfValue multiplies by the rate and divides by 100000. Under
    // Downward each step rounds down, so the result is the exact value cut at
    // 19 digits. The staged division by 100000 loses nothing, which the cases
    // with products of 19 digits or fewer check.
    void
    testTenthBipsOfValueDownward()
    {
        testcase("tenthBipsOfValue: Downward");

        NumberRoundModeGuard const guard{Number::RoundingMode::Downward};

        // 1428571428571428571 * 77 / 100000 = 1099999999999999.99967, cut at
        // 19 digits.
        Number const cut =
            tenthBipsOfValue(Number{1'428'571'428'571'428'571LL, 0}, TenthBips32{77});
        BEAST_EXPECT(cut == Number(1'099'999'999'999'999'999LL, -3));

        // A product of 19 digits or fewer is exact.
        Number const small =
            tenthBipsOfValue(Number{1'234'567'890'123'456'789LL, 0}, TenthBips32{1});
        BEAST_EXPECT(small == Number(1'234'567'890'123'456'789LL, -5));
        Number const unit = tenthBipsOfValue(Number{123, 0}, TenthBips32{100'000});
        BEAST_EXPECT(unit == Number(123, 0));
    }

    void
    testTryOverpaymentNoInterestNoFee()
    {
        // This test ensures that overpayment with no interest works correctly.
        testcase("tryOverpayment - No Interest No Fee");

        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{0};  // 0%
        TenthBips32 const loanInterestRate{0};   // 0%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);
        Number const overpaymentAmount{50};

        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentAmount,
            TenthBips32(0),
            TenthBips32(0),
            managementFeeRate);

        auto const loanProperties = computeLoanProperties(
            env.current()->rules(),
            asset,
            loanPrincipal,
            loanInterestRate,
            paymentInterval,
            paymentsRemaining,
            managementFeeRate,
            loanScale);

        auto const ret = tryOverpayment(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentComponents,
            loanProperties.loanState,
            loanProperties.periodicPayment,
            periodicRate,
            paymentsRemaining,
            managementFeeRate,
            env.journal);

        BEAST_EXPECT(ret);

        auto const& [actualPaymentParts, newLoanProperties] = *ret;
        auto const& newState = newLoanProperties.loanState;

        // =========== VALIDATE PAYMENT PARTS ===========
        BEAST_EXPECTS(
            actualPaymentParts.valueChange == 0,
            " valueChange mismatch: expected 0, got " + to_string(actualPaymentParts.valueChange));

        BEAST_EXPECTS(
            actualPaymentParts.feePaid == 0,
            " feePaid mismatch: expected 0, got " + to_string(actualPaymentParts.feePaid));

        BEAST_EXPECTS(
            actualPaymentParts.interestPaid == 0,
            " interestPaid mismatch: expected 0, got " +
                to_string(actualPaymentParts.interestPaid));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid == overpaymentAmount,
            " principalPaid mismatch: expected " + to_string(overpaymentAmount) + ", got " +
                to_string(actualPaymentParts.principalPaid));

        // =========== VALIDATE STATE CHANGES ===========
        BEAST_EXPECTS(
            loanProperties.loanState.interestDue - newState.interestDue == 0,
            " interest change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.interestDue - newState.interestDue));

        BEAST_EXPECTS(
            loanProperties.loanState.managementFeeDue - newState.managementFeeDue == 0,
            " management fee change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.managementFeeDue - newState.managementFeeDue));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid ==
                loanProperties.loanState.principalOutstanding - newState.principalOutstanding,
            " principalPaid mismatch: expected " +
                to_string(
                    loanProperties.loanState.principalOutstanding - newState.principalOutstanding) +
                ", got " + to_string(actualPaymentParts.principalPaid));
    }

    void
    testTryOverpaymentNoInterestOverpaymentFee()
    {
        testcase("tryOverpayment - No Interest With Overpayment Fee");

        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{0};  // 0%
        TenthBips32 const loanInterestRate{0};   // 0%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);

        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            Number{50, 0},
            TenthBips32(0),
            TenthBips32(10'000),  // 10% overpayment fee
            managementFeeRate);

        auto const loanProperties = computeLoanProperties(
            env.current()->rules(),
            asset,
            loanPrincipal,
            loanInterestRate,
            paymentInterval,
            paymentsRemaining,
            managementFeeRate,
            loanScale);

        auto const ret = tryOverpayment(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentComponents,
            loanProperties.loanState,
            loanProperties.periodicPayment,
            periodicRate,
            paymentsRemaining,
            managementFeeRate,
            env.journal);

        BEAST_EXPECT(ret);

        auto const& [actualPaymentParts, newLoanProperties] = *ret;
        auto const& newState = newLoanProperties.loanState;

        // =========== VALIDATE PAYMENT PARTS ===========
        BEAST_EXPECTS(
            actualPaymentParts.valueChange == 0,
            " valueChange mismatch: expected 0, got " + to_string(actualPaymentParts.valueChange));

        BEAST_EXPECTS(
            actualPaymentParts.feePaid == 5,
            " feePaid mismatch: expected 5, got " + to_string(actualPaymentParts.feePaid));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid == 45,
            " principalPaid mismatch: expected 45, got `" +
                to_string(actualPaymentParts.principalPaid));

        BEAST_EXPECTS(
            actualPaymentParts.interestPaid == 0,
            " interestPaid mismatch: expected 0, got " +
                to_string(actualPaymentParts.interestPaid));

        // =========== VALIDATE STATE CHANGES ===========
        // With no Loan interest, interest outstanding should not change
        BEAST_EXPECTS(
            loanProperties.loanState.interestDue - newState.interestDue == 0,
            " interest change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.interestDue - newState.interestDue));

        // With no Loan management fee, management fee due should not change
        BEAST_EXPECTS(
            loanProperties.loanState.managementFeeDue - newState.managementFeeDue == 0,
            " management fee change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.managementFeeDue - newState.managementFeeDue));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid ==
                loanProperties.loanState.principalOutstanding - newState.principalOutstanding,
            " principalPaid mismatch: expected " +
                to_string(
                    loanProperties.loanState.principalOutstanding - newState.principalOutstanding) +
                ", got " + to_string(actualPaymentParts.principalPaid));
    }

    void
    testTryOverpaymentLoanInterestNoOverpaymentFees()
    {
        testcase("tryOverpayment - Loan Interest, No Overpayment Fees");

        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{0};      // 0%
        TenthBips32 const loanInterestRate{10'000};  // 10%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);

        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            Number{50, 0},
            TenthBips32(0),  // no overpayment interest
            TenthBips32(0),  // 0% overpayment fee
            managementFeeRate);

        auto const loanProperties = computeLoanProperties(
            env.current()->rules(),
            asset,
            loanPrincipal,
            loanInterestRate,
            paymentInterval,
            paymentsRemaining,
            managementFeeRate,
            loanScale);

        auto const ret = tryOverpayment(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentComponents,
            loanProperties.loanState,
            loanProperties.periodicPayment,
            periodicRate,
            paymentsRemaining,
            managementFeeRate,
            env.journal);

        BEAST_EXPECT(ret);

        auto const& [actualPaymentParts, newLoanProperties] = *ret;
        auto const& newState = newLoanProperties.loanState;

        // =========== VALIDATE PAYMENT PARTS ===========
        // with no overpayment interest portion, value change should equal
        // interest decrease
        BEAST_EXPECTS(
            (actualPaymentParts.valueChange == Number{-228802, -5}),
            " valueChange mismatch: expected " + to_string(Number{-228802, -5}) + ", got " +
                to_string(actualPaymentParts.valueChange));

        // with no fee portion, fee paid should be zero
        BEAST_EXPECTS(
            actualPaymentParts.feePaid == 0,
            " feePaid mismatch: expected 0, got " + to_string(actualPaymentParts.feePaid));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid == 50,
            " principalPaid mismatch: expected 50, got `" +
                to_string(actualPaymentParts.principalPaid));

        // with no interest portion, interest paid should be zero
        BEAST_EXPECTS(
            actualPaymentParts.interestPaid == 0,
            " interestPaid mismatch: expected 0, got " +
                to_string(actualPaymentParts.interestPaid));

        // =========== VALIDATE STATE CHANGES ===========
        BEAST_EXPECTS(
            actualPaymentParts.principalPaid ==
                loanProperties.loanState.principalOutstanding - newState.principalOutstanding,
            " principalPaid mismatch: expected " +
                to_string(
                    loanProperties.loanState.principalOutstanding - newState.principalOutstanding) +
                ", got " + to_string(actualPaymentParts.principalPaid));

        BEAST_EXPECTS(
            actualPaymentParts.valueChange ==
                newState.interestDue - loanProperties.loanState.interestDue,
            " valueChange mismatch: expected " +
                to_string(newState.interestDue - loanProperties.loanState.interestDue) + ", got " +
                to_string(actualPaymentParts.valueChange));

        // With no Loan management fee, management fee due should not change
        BEAST_EXPECTS(
            loanProperties.loanState.managementFeeDue - newState.managementFeeDue == 0,
            " management fee change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.managementFeeDue - newState.managementFeeDue));
    }

    void
    testTryOverpaymentLoanInterestOverpaymentInterest()
    {
        testcase("tryOverpayment - Loan Interest, Overpayment Interest, No Fee");

        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{0};      // 0%
        TenthBips32 const loanInterestRate{10'000};  // 10%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);

        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            Number{50, 0},
            TenthBips32(10'000),  // 10% overpayment interest
            TenthBips32(0),       // 0% overpayment fee
            managementFeeRate);

        auto const loanProperties = computeLoanProperties(
            env.current()->rules(),
            asset,
            loanPrincipal,
            loanInterestRate,
            paymentInterval,
            paymentsRemaining,
            managementFeeRate,
            loanScale);

        auto const ret = tryOverpayment(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentComponents,
            loanProperties.loanState,
            loanProperties.periodicPayment,
            periodicRate,
            paymentsRemaining,
            managementFeeRate,
            env.journal);

        BEAST_EXPECT(ret);

        auto const& [actualPaymentParts, newLoanProperties] = *ret;
        auto const& newState = newLoanProperties.loanState;

        // =========== VALIDATE PAYMENT PARTS ===========
        // with overpayment interest portion, interest paid should be 5
        BEAST_EXPECTS(
            actualPaymentParts.interestPaid == 5,
            " interestPaid mismatch: expected 5, got " +
                to_string(actualPaymentParts.interestPaid));

        // With overpayment interest portion, value change should equal the
        // interest decrease plus overpayment interest portion
        BEAST_EXPECTS(
            (actualPaymentParts.valueChange ==
             Number{-205922, -5} + actualPaymentParts.interestPaid),
            " valueChange mismatch: expected " +
                to_string(actualPaymentParts.valueChange - actualPaymentParts.interestPaid) +
                ", got " + to_string(actualPaymentParts.valueChange));

        // with no fee portion, fee paid should be zero
        BEAST_EXPECTS(
            actualPaymentParts.feePaid == 0,
            " feePaid mismatch: expected 0, got " + to_string(actualPaymentParts.feePaid));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid == 45,
            " principalPaid mismatch: expected 45, got `" +
                to_string(actualPaymentParts.principalPaid));

        // =========== VALIDATE STATE CHANGES ===========
        BEAST_EXPECTS(
            actualPaymentParts.principalPaid ==
                loanProperties.loanState.principalOutstanding - newState.principalOutstanding,
            " principalPaid mismatch: expected " +
                to_string(
                    loanProperties.loanState.principalOutstanding - newState.principalOutstanding) +
                ", got " + to_string(actualPaymentParts.principalPaid));

        // The change in interest is equal to the value change sans the
        // overpayment interest
        BEAST_EXPECTS(
            actualPaymentParts.valueChange - actualPaymentParts.interestPaid ==
                newState.interestDue - loanProperties.loanState.interestDue,
            " valueChange mismatch: expected " +
                to_string(
                    newState.interestDue - loanProperties.loanState.interestDue +
                    actualPaymentParts.interestPaid) +
                ", got " + to_string(actualPaymentParts.valueChange));

        // With no Loan management fee, management fee due should not change
        BEAST_EXPECTS(
            loanProperties.loanState.managementFeeDue - newState.managementFeeDue == 0,
            " management fee change mismatch: expected 0, got " +
                to_string(loanProperties.loanState.managementFeeDue - newState.managementFeeDue));
    }

    void
    testTryOverpaymentLoanInterestFeeOverpaymentInterestNoFee()
    {
        testcase(
            "tryOverpayment - Loan Interest and Fee, Overpayment Interest, No "
            "Fee");

        using namespace jtx;
        using namespace xrpl::detail;

        Env const env{*this};
        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{10'000};  // 10%
        TenthBips32 const loanInterestRate{10'000};   // 10%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);

        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            Number{50, 0},
            TenthBips32(10'000),  // 10% overpayment interest
            TenthBips32(0),       // 0% overpayment fee
            managementFeeRate);

        auto const loanProperties = computeLoanProperties(
            env.current()->rules(),
            asset,
            loanPrincipal,
            loanInterestRate,
            paymentInterval,
            paymentsRemaining,
            managementFeeRate,
            loanScale);

        auto const ret = tryOverpayment(
            env.current()->rules(),
            asset,
            loanScale,
            overpaymentComponents,
            loanProperties.loanState,
            loanProperties.periodicPayment,
            periodicRate,
            paymentsRemaining,
            managementFeeRate,
            env.journal);

        BEAST_EXPECT(ret);

        auto const& [actualPaymentParts, newLoanProperties] = *ret;
        auto const& newState = newLoanProperties.loanState;

        // =========== VALIDATE PAYMENT PARTS ===========

        // Since there is loan management fee, the fee is charged against
        // overpayment interest portion first, so interest paid remains 4.5
        BEAST_EXPECTS(
            (actualPaymentParts.interestPaid == Number{45, -1}),
            " interestPaid mismatch: expected 4.5, got " +
                to_string(actualPaymentParts.interestPaid));

        // With overpayment interest portion, value change should equal the
        // interest decrease plus overpayment interest portion
        BEAST_EXPECTS(
            (actualPaymentParts.valueChange ==
             Number{-185329, -5} + actualPaymentParts.interestPaid),
            " valueChange mismatch: expected " +
                to_string(Number{-185329, -5} + actualPaymentParts.interestPaid) + ", got " +
                to_string(actualPaymentParts.valueChange));

        // While there is no overpayment fee, fee paid should equal the
        // management fee charged against the overpayment interest portion
        BEAST_EXPECTS(
            (actualPaymentParts.feePaid == Number{5, -1}),
            " feePaid mismatch: expected 0.5, got " + to_string(actualPaymentParts.feePaid));

        BEAST_EXPECTS(
            actualPaymentParts.principalPaid == 45,
            " principalPaid mismatch: expected 45, got `" +
                to_string(actualPaymentParts.principalPaid));

        // =========== VALIDATE STATE CHANGES ===========
        BEAST_EXPECTS(
            actualPaymentParts.principalPaid ==
                loanProperties.loanState.principalOutstanding - newState.principalOutstanding,
            " principalPaid mismatch: expected " +
                to_string(
                    loanProperties.loanState.principalOutstanding - newState.principalOutstanding) +
                ", got " + to_string(actualPaymentParts.principalPaid));

        // Note that the management fee value change is not captured, as this
        // value is not needed to correctly update the Vault state.
        BEAST_EXPECTS(
            (newState.managementFeeDue - loanProperties.loanState.managementFeeDue ==
             Number{-20593, -5}),
            " management fee change mismatch: expected " + to_string(Number{-20593, -5}) +
                ", got " +
                to_string(newState.managementFeeDue - loanProperties.loanState.managementFeeDue));

        BEAST_EXPECTS(
            actualPaymentParts.valueChange - actualPaymentParts.interestPaid ==
                newState.interestDue - loanProperties.loanState.interestDue,
            " valueChange mismatch: expected " +
                to_string(newState.interestDue - loanProperties.loanState.interestDue) + ", got " +
                to_string(actualPaymentParts.valueChange - actualPaymentParts.interestPaid));
    }

    void
    testTryOverpaymentLoanInterestFeeOverpaymentInterestFee()
    {
        testcase("tryOverpayment - Loan Interest, Fee, Overpayment Interest, Fee");

        using namespace jtx;
        using namespace xrpl::detail;

        Account const issuer{"issuer"};
        PrettyAsset const asset = issuer["USD"];
        std::int32_t const loanScale = -5;
        TenthBips16 const managementFeeRate{10'000};  // 10%
        TenthBips32 const loanInterestRate{10'000};   // 10%
        Number const loanPrincipal{1'000};
        std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
        std::uint32_t const paymentsRemaining = 10;
        auto const periodicRate = loanPeriodicRate(loanInterestRate, paymentInterval);

        Env const env{*this};
        auto const overpaymentComponents = computeOverpaymentComponents(
            env.current()->rules(),
            asset,
            loanScale,
            Number{50, 0},
            TenthBips32(10'000),  // 10% overpayment interest
            TenthBips32(10'000),  // 10% overpayment fee
            managementFeeRate);

        struct Outcome
        {
            LoanPaymentParts parts;
            LoanState oldState;
            LoanState newState;
        };

        // Run tryOverpayment under a given amendment set. At this (non-near-zero)
        // rate computeLoanProperties is amendment-independent, so the loan state
        // is identical across the amendment; only tryOverpayment's fixCleanup3_2_0
        // behaviour (the exact-principal pin and the management-fee re-derivation
        // from that principal) differs.
        auto const run = [&](FeatureBitset features) -> std::optional<Outcome> {
            Env const env{*this, features};
            auto const loanProperties = computeLoanProperties(
                env.current()->rules(),
                asset,
                loanPrincipal,
                loanInterestRate,
                paymentInterval,
                paymentsRemaining,
                managementFeeRate,
                loanScale);
            auto const ret = tryOverpayment(
                env.current()->rules(),
                asset,
                loanScale,
                overpaymentComponents,
                loanProperties.loanState,
                loanProperties.periodicPayment,
                periodicRate,
                paymentsRemaining,
                managementFeeRate,
                env.journal);
            if (!BEAST_EXPECT(ret))
                return std::nullopt;
            return Outcome{
                .parts = ret->first,
                .oldState = loanProperties.loanState,
                .newState = ret->second.loanState,
            };
        };

        // fixLendingProtocolV1_2 carries the old rounding into the new value and rounds
        // the management fee cut up; it is checked separately below.
        auto const fixedOpt = run(testableAmendments() - fixLendingProtocolV1_2);
        auto const legacyOpt = run(testableAmendments() - fixCleanup3_2_0 - fixLendingProtocolV1_2);
        auto const scheduledOpt = run(testableAmendments());
        if (!fixedOpt || !legacyOpt || !scheduledOpt)
        {
            BEAST_EXPECT(fixedOpt.has_value());
            BEAST_EXPECT(legacyOpt.has_value());
            BEAST_EXPECT(scheduledOpt.has_value());
            return;
        }
        Outcome const& scheduled = *scheduledOpt;
        // Under fixLendingProtocolV1_2 the new value is the scheduled value of the
        // new periodic payment plus the rounding the old value held, rounded up, and
        // the management fee falls by the rounded-up share of the drop in gross
        // interest.
        BEAST_EXPECT((scheduled.newState.valueOutstanding == Number{100'393'006, -5}));
        BEAST_EXPECT((scheduled.newState.principalOutstanding == Number{960}));
        BEAST_EXPECT((scheduled.newState.managementFeeDue == Number{439'299, -5}));
        BEAST_EXPECT(
            (scheduled.parts.valueChange == Number{-164'736, -5} + scheduled.parts.interestPaid));
        Outcome const& fixed = *fixedOpt;
        Outcome const& legacy = *legacyOpt;

        // Components that the amendment does not change. The management fee is
        // charged against the overpayment interest portion first, so interest
        // paid stays 4.5 and fee paid 5.5; the principal repaid is 40 in both.
        auto const checkCommon = [&](Outcome const& o, char const* tag) {
            BEAST_EXPECTS(
                (o.parts.interestPaid == Number{45, -1}),
                std::string(tag) + " interestPaid " + to_string(o.parts.interestPaid));
            BEAST_EXPECTS(
                (o.parts.feePaid == Number{55, -1}),
                std::string(tag) + " feePaid " + to_string(o.parts.feePaid));
            BEAST_EXPECTS(
                o.parts.principalPaid == 40,
                std::string(tag) + " principalPaid " + to_string(o.parts.principalPaid));
            BEAST_EXPECT(
                o.parts.principalPaid ==
                o.oldState.principalOutstanding - o.newState.principalOutstanding);
            // v = p + i + m identity: the non-interest part of valueChange equals
            // the interest-due change.
            BEAST_EXPECT(
                o.parts.valueChange - o.parts.interestPaid ==
                o.newState.interestDue - o.oldState.interestDue);
        };
        checkCommon(fixed, "fixed");
        checkCommon(legacy, "legacy");
        checkCommon(scheduled, "scheduled");

        // With fixCleanup3_2_0 the management fee is re-derived from the exact
        // principal; without it, from the one-scale-unit-high round-trip
        // principal. So the management fee outstanding (and hence the value
        // change, via v = p + i + m) differ by exactly one scale-unit (1e-5 at
        // loanScale -5) between the two paths.
        BEAST_EXPECT((fixed.parts.valueChange == Number{-164738, -5} + fixed.parts.interestPaid));
        BEAST_EXPECT(
            (fixed.newState.managementFeeDue - fixed.oldState.managementFeeDue ==
             Number{-18303, -5}));
        BEAST_EXPECT((legacy.parts.valueChange == Number{-164737, -5} + legacy.parts.interestPaid));
        BEAST_EXPECT(
            (legacy.newState.managementFeeDue - legacy.oldState.managementFeeDue ==
             Number{-18304, -5}));
    }

    void
    testInstantRecognitionLoanOriginationDeltas()
    {
        using namespace xrpl::instant_recognition;

        struct TestCase
        {
            std::string name;
            Number principalRequested;
            Number interestDue;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero interest",
                .principalRequested = Number{1'000},
                .interestDue = Number{0},
            },
            {
                .name = "Nonzero interest",
                .principalRequested = Number{1'000},
                .interestDue = Number{75},
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("instant_recognition::loanOriginationDeltas: " + tc.name);

            auto const deltas = loanOriginationDeltas(tc.principalRequested, tc.interestDue);
            BEAST_EXPECTS(
                deltas.assetsTotalDelta == tc.interestDue,
                "assetsTotalDelta mismatch: expected " + to_string(tc.interestDue) + ", got " +
                    to_string(deltas.assetsTotalDelta));
            BEAST_EXPECTS(
                deltas.debtTotalDelta == tc.principalRequested + tc.interestDue,
                "debtTotalDelta mismatch: expected " +
                    to_string(tc.principalRequested + tc.interestDue) + ", got " +
                    to_string(deltas.debtTotalDelta));
        }
    }

    void
    testCashBasisLoanOriginationDeltas()
    {
        using namespace xrpl::cash_basis;

        testcase("cash_basis::loanOriginationDeltas: interestDue is ignored");

        Number const principalRequested{1'000};
        Number const interestDue{75};

        auto const deltas = loanOriginationDeltas(principalRequested);
        BEAST_EXPECTS(
            deltas.assetsTotalDelta == 0,
            "assetsTotalDelta mismatch: expected 0, got " + to_string(deltas.assetsTotalDelta));
        BEAST_EXPECTS(
            deltas.debtTotalDelta == principalRequested,
            "debtTotalDelta mismatch: expected " + to_string(principalRequested) + ", got " +
                to_string(deltas.debtTotalDelta));
    }

    void
    testInstantRecognitionLoanOriginationExceedsVaultMaximum()
    {
        using namespace xrpl::instant_recognition;

        struct TestCase
        {
            std::string name;
            Number vaultMaximum;
            Number vaultTotal;
            Number interestDue;
            bool expected;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "No maximum configured",
                .vaultMaximum = Number{0},
                .vaultTotal = Number{900},
                .interestDue = Number{1'000},
                .expected = false,
            },
            {
                .name = "Interest fits under headroom",
                .vaultMaximum = Number{1'000},
                .vaultTotal = Number{900},
                .interestDue = Number{50},
                .expected = false,
            },
            {
                .name = "Interest exactly fills headroom",
                .vaultMaximum = Number{1'000},
                .vaultTotal = Number{900},
                .interestDue = Number{100},
                .expected = false,
            },
            {
                .name = "Interest exceeds headroom",
                .vaultMaximum = Number{1'000},
                .vaultTotal = Number{900},
                .interestDue = Number{101},
                .expected = true,
            },
        };

        for (auto const& tc : testCases)
        {
            testcase("instant_recognition::loanOriginationExceedsVaultMaximum: " + tc.name);
            BEAST_EXPECT(
                loanOriginationExceedsVaultMaximum(
                    tc.vaultMaximum, tc.vaultTotal, tc.interestDue) == tc.expected);
        }
    }

    // Constructs a minimal ltLOAN SLE with just the fields needed by
    // loanVaultExposure. Mirrors the bare-SLE pattern used by
    // testCanApplyToBrokerCover for ltLOAN_BROKER.
    static std::shared_ptr<SLE>
    makeLoanSle(
        Number const& totalValueOutstanding,
        Number const& principalOutstanding,
        Number const& managementFeeOutstanding)
    {
        auto sle = std::make_shared<SLE>(ltLOAN, UInt256{1u});
        sle->at(sfTotalValueOutstanding) = totalValueOutstanding;
        sle->at(sfPrincipalOutstanding) = principalOutstanding;
        sle->at(sfManagementFeeOutstanding) = managementFeeOutstanding;
        return sle;
    }

    // Constructs a minimal ltVAULT SLE with just LEVersion set (or left
    // absent), for exercising the dispatchers' per-Vault gating.
    static std::shared_ptr<SLE>
    makeVaultSle(
        std::optional<VaultVersion> leVersion = std::nullopt,
        std::optional<Number> assetsMaximum = std::nullopt,
        std::optional<Number> assetsTotal = std::nullopt)
    {
        auto sle = std::make_shared<SLE>(ltVAULT, UInt256{2u});
        if (leVersion)
            sle->at(sfLEVersion) = std::to_underlying(*leVersion);
        if (assetsMaximum)
            sle->at(sfAssetsMaximum) = *assetsMaximum;
        if (assetsTotal)
            sle->at(sfAssetsTotal) = *assetsTotal;
        return sle;
    }

    void
    testInstantRecognitionLoanVaultExposure()
    {
        testcase("instant_recognition::loanVaultExposure");

        auto const sle = makeLoanSle(Number{1'000}, Number{800}, Number{50});
        BEAST_EXPECT(xrpl::instant_recognition::loanVaultExposure(sle) == Number{950});
    }

    void
    testCashBasisLoanVaultExposure()
    {
        testcase("cash_basis::loanVaultExposure");

        auto const sle = makeLoanSle(Number{1'000}, Number{800}, Number{50});
        BEAST_EXPECT(xrpl::cash_basis::loanVaultExposure(sle) == Number{800});
    }

    void
    testLoanPaymentDeltas()
    {
        // principalPaid, interestPaid, feePaid, valueChange are all distinct
        // and nonzero, with a nonzero valueChange simulating a late-payment
        // penalty, so InstantRecognition's formula is meaningfully exercised.
        LoanPaymentParts const parts{
            .principalPaid = Number{100},
            .interestPaid = Number{20},
            .valueChange = Number{5},
            .feePaid = Number{3},
        };

        {
            testcase("instant_recognition::loanPaymentDeltas: nonzero valueChange");
            auto const deltas = xrpl::instant_recognition::loanPaymentDeltas(parts);
            BEAST_EXPECT(deltas.assetsTotalDelta == parts.valueChange);
            BEAST_EXPECT(
                deltas.debtTotalDelta ==
                (parts.principalPaid + parts.interestPaid) - parts.valueChange);
        }

        {
            testcase("cash_basis::loanPaymentDeltas: nonzero valueChange ignored");
            auto const deltas = xrpl::cash_basis::loanPaymentDeltas(parts);
            BEAST_EXPECT(deltas.assetsTotalDelta == parts.interestPaid);
            BEAST_EXPECT(deltas.debtTotalDelta == parts.principalPaid);
        }
    }

    void
    testLoanOriginationDeltasDispatcher()
    {
        using namespace jtx;

        Number const principalRequested{1'000};
        Number const interestDue{75};

        auto const legacyVault = makeVaultSle();

        {
            testcase(
                "loanOriginationDeltas dispatcher: amendment enabled, legacy vault picks "
                "InstantRecognition");
            Env const env{*this};
            auto const deltas = loanOriginationDeltas(legacyVault, principalRequested, interestDue);
            auto const expected =
                xrpl::instant_recognition::loanOriginationDeltas(principalRequested, interestDue);
            BEAST_EXPECT(deltas.assetsTotalDelta == expected.assetsTotalDelta);
            BEAST_EXPECT(deltas.debtTotalDelta == expected.debtTotalDelta);
        }

        {
            testcase(
                "loanOriginationDeltas dispatcher: CashBasis and FixedPrecision "
                "Vaults pick cash-basis accounting");
            Env const env{*this};
            for (auto const version : {VaultVersion::CashBasis, VaultVersion::FixedPrecision})
            {
                auto const deltas =
                    loanOriginationDeltas(makeVaultSle(version), principalRequested, interestDue);
                auto const expected = xrpl::cash_basis::loanOriginationDeltas(principalRequested);
                BEAST_EXPECT(deltas.assetsTotalDelta == expected.assetsTotalDelta);
                BEAST_EXPECT(deltas.debtTotalDelta == expected.debtTotalDelta);
            }
        }
    }

    void
    testLoanOriginationExceedsVaultMaximumDispatcher()
    {
        using namespace jtx;

        Number const vaultMaximum{1'000};
        Number const vaultTotal{900};
        // Exceeds InstantRecognition's headroom (100), but must never trip CashBasis.
        Number const interestDue{101};

        auto const legacyVault = makeVaultSle(std::nullopt, vaultMaximum, vaultTotal);

        {
            testcase(
                "loanOriginationExceedsVaultMaximum dispatcher: amendment enabled, legacy vault "
                "picks InstantRecognition");
            Env const env{*this};
            BEAST_EXPECT(
                loanOriginationExceedsVaultMaximum(legacyVault, vaultTotal, interestDue) ==
                xrpl::instant_recognition::loanOriginationExceedsVaultMaximum(
                    vaultMaximum, vaultTotal, interestDue));
        }

        {
            testcase(
                "loanOriginationExceedsVaultMaximum dispatcher: CashBasis and "
                "FixedPrecision Vaults pick cash-basis accounting");
            Env const env{*this};
            for (auto const version : {VaultVersion::CashBasis, VaultVersion::FixedPrecision})
            {
                BEAST_EXPECT(
                    loanOriginationExceedsVaultMaximum(
                        makeVaultSle(version, vaultMaximum, vaultTotal), vaultTotal, interestDue) ==
                    false);
            }
        }
    }

    void
    testLoanVaultExposureDispatcher()
    {
        using namespace jtx;

        auto const legacyVault = makeVaultSle();

        {
            testcase(
                "loanVaultExposure dispatcher: amendment enabled, legacy vault picks "
                "InstantRecognition");
            Env const env{*this};
            auto const sle = makeLoanSle(Number{1'000}, Number{800}, Number{50});
            BEAST_EXPECT(
                loanVaultExposure(legacyVault, sle) ==
                xrpl::instant_recognition::loanVaultExposure(sle));
        }

        {
            testcase(
                "loanVaultExposure dispatcher: CashBasis and FixedPrecision "
                "Vaults pick cash-basis accounting");
            Env const env{*this};
            auto const sle = makeLoanSle(Number{1'000}, Number{800}, Number{50});
            for (auto const version : {VaultVersion::CashBasis, VaultVersion::FixedPrecision})
            {
                BEAST_EXPECT(
                    loanVaultExposure(makeVaultSle(version), sle) ==
                    xrpl::cash_basis::loanVaultExposure(sle));
            }
        }
    }

    void
    testLoanPaymentDeltasDispatcher()
    {
        using namespace jtx;

        LoanPaymentParts const parts{
            .principalPaid = Number{100},
            .interestPaid = Number{20},
            .valueChange = Number{5},
            .feePaid = Number{3},
        };

        auto const legacyVault = makeVaultSle();

        {
            testcase(
                "loanPaymentDeltas dispatcher: amendment enabled, legacy vault picks "
                "InstantRecognition");
            Env const env{*this};
            auto const deltas = loanPaymentDeltas(legacyVault, parts);
            auto const expected = xrpl::instant_recognition::loanPaymentDeltas(parts);
            BEAST_EXPECT(deltas.assetsTotalDelta == expected.assetsTotalDelta);
            BEAST_EXPECT(deltas.debtTotalDelta == expected.debtTotalDelta);
        }

        {
            testcase(
                "loanPaymentDeltas dispatcher: CashBasis and FixedPrecision "
                "Vaults pick cash-basis accounting");
            Env const env{*this};
            for (auto const version : {VaultVersion::CashBasis, VaultVersion::FixedPrecision})
            {
                auto const deltas = loanPaymentDeltas(makeVaultSle(version), parts);
                auto const expected = xrpl::cash_basis::loanPaymentDeltas(parts);
                BEAST_EXPECT(deltas.assetsTotalDelta == expected.assetsTotalDelta);
                BEAST_EXPECT(deltas.debtTotalDelta == expected.debtTotalDelta);
            }
        }
    }

public:
    void
    testCanApplyToBrokerCover()
    {
        using namespace jtx;

        Account const issuer{"issuer"};
        PrettyAsset const iou = issuer["IOU"];

        // sfCoverAvailable = Number{10} on an IOU → STAmount exponent = -14,
        // so coverScale = -14.  The ULP boundary is 5e-15; anything below
        // that rounds to zero at cover scale.  Number{1,-16} = 1e-16 is our
        // representative sub-ULP probe.
        struct TestCase
        {
            std::string name;
            Number coverAvailable;
            STAmount amount;
            TER expected;
        };

        auto const testCases = std::vector<TestCase>{
            {
                .name = "Zero amount",
                .coverAvailable = Number{10},
                .amount = STAmount{iou, Number{0}},
                .expected = tecPRECISION_LOSS,
            },
            {
                .name = "Rounds to zero at cover scale",
                .coverAvailable = Number{10},
                .amount = STAmount{iou, Number{1, -16}},
                .expected = tecPRECISION_LOSS,
            },
            {
                .name = "Zero coverAvailable, whole-unit amount",
                // coverScale = 0 (zero STAmount exponent); 1 IOU is not
                // zero at integer scale → tesSUCCESS.
                .coverAvailable = Number{0},
                .amount = STAmount{iou, Number{1}},
                .expected = tesSUCCESS,
            },
            {
                .name = "Supra-ULP amount",
                .coverAvailable = Number{10},
                .amount = STAmount{iou, Number{1, -13}},
                .expected = tesSUCCESS,
            },
            {
                // CoverAvailable 1e10 is exponent -5. 1e-6 is non-zero at
                // FixedPrecision P=6, but ToNearest at the live cover
                // exponent rounds it to zero. Withdraw/clawback skip this
                // helper for FixedPrecision so a re-fining outflow can
                // succeed.
                .name = "Coarsened live scale rejects re-fining amount",
                .coverAvailable = Number{1, 10},
                .amount = STAmount{iou, Number{1, -6}},
                .expected = tecPRECISION_LOSS,
            },
        };

        Env const env{*this};

        for (auto const& tc : testCases)
        {
            testcase("canApplyToBrokerCover: " + tc.name);
            auto const sle = std::make_shared<SLE>(ltLOAN_BROKER, UInt256{1u});
            sle->at(sfCoverAvailable) = tc.coverAvailable;
            BEAST_EXPECT(
                canApplyToBrokerCover(*env.current(), sle, iou, tc.amount, env.journal, "test") ==
                tc.expected);
        }

        // Amendment off → guard is bypassed regardless of amount.
        {
            testcase("canApplyToBrokerCover: amendment disabled");
            Env const envOff{*this, testableAmendments() - fixCleanup3_2_0};
            auto const sle = std::make_shared<SLE>(ltLOAN_BROKER, UInt256{1u});
            sle->at(sfCoverAvailable) = Number{10};
            BEAST_EXPECT(
                canApplyToBrokerCover(
                    *envOff.current(),
                    sle,
                    iou,
                    STAmount{iou, Number{0}},
                    envOff.journal,
                    "test") == tesSUCCESS);
        }

        testcase("minimumBrokerCover: FixedPrecision uses base scale");
        auto const makeVault = [&](VaultVersion version) {
            auto vault = std::make_shared<SLE>(ltVAULT, uint256{2u});
            vault->setFieldIssue(sfAsset, STIssue{sfAsset, iou});
            vault->at(sfAssetsTotal) = Number{1};
            vault->at(sfScale) = 6;
            vault->at(sfLEVersion) = std::to_underlying(version);
            associateAsset(*vault, iou);
            return vault;
        };

        Number const debtTotal{15, -2};
        TenthBips32 const coverRate{1};
        BEAST_EXPECT(
            (minimumBrokerCover(debtTotal, coverRate, makeVault(VaultVersion::FixedPrecision)) ==
             Number{2, -6}));
        BEAST_EXPECT(
            (minimumBrokerCover(debtTotal, coverRate, makeVault(VaultVersion::CashBasis)) ==
             Number{15, -7}));
    }

    // Targeted unit test for getLoanDefaultFreezeExemptAccounts(): builds a real
    // (XRP, so no trust lines needed) Vault/LoanBroker/Loan chain, then calls
    // the function directly against hand-picked, unsubmitted transactions
    // (via env.jt(), which never touches the ledger) to exercise every early
    // return and the success path precisely.
    void
    testLoanDefaultFreezeExemptAccounts()
    {
        using namespace jtx;
        using namespace loan;

        testcase("getLoanDefaultFreezeExemptAccounts");

        Account const lender{"lender"};
        Account const borrower{"borrower"};

        Env env{*this};
        Vault const vault{env};
        env.fund(XRP(10'000), lender, borrower);
        env.close();

        // Under featureLendingProtocolV1_1 LoanBrokerSet::preclaim only
        // accepts closed-ended vaults, so build one with a near-future
        // SubscriptionDate, deposit while still in the Subscription phase,
        // and advance past SubscriptionDate before creating the broker.
        auto [vaultTx, vaultKeylet, subscriptionDate] =
            vault.createClosedEnded({.owner = lender, .asset = xrpIssue()});
        env(vaultTx);
        env.close();
        env(vault.deposit({.depositor = lender, .id = vaultKeylet.key, .amount = XRP(1'000)}));
        env.close();

        vault.closePastSubscription(subscriptionDate);

        auto const brokerKeylet =
            keylet::loanBroker(lender.id(), SeqProxy::rawSequence(env.seq(lender)));
        env(loan_broker::set(lender, vaultKeylet.key));
        env.close();

        env(set(borrower, brokerKeylet.key, Number{200'000}),
            Sig(sfCounterpartySignature, lender),
            Fee(env.current()->fees().base * 2));
        env.close();

        auto const loanKeylet = keylet::loan(brokerKeylet.key, SeqProxy::rawSequence(1));

        // Not a LoanManage transaction at all.
        {
            auto const jt = env.jt(jtx::pay(lender, borrower, XRP(1)));
            BEAST_EXPECT(!getLoanDefaultFreezeExemptAccounts(*env.current(), *jt.stx));
        }

        // LoanManage, but not the tfLoanDefault flag.
        {
            auto const jt = env.jt(manage(lender, loanKeylet.key, tfLoanImpair));
            BEAST_EXPECT(!getLoanDefaultFreezeExemptAccounts(*env.current(), *jt.stx));
        }

        // tfLoanDefault, but fixCleanup3_4_0 is disabled.
        {
            env.disableFeature(fixCleanup3_4_0);
            auto const jt = env.jt(manage(lender, loanKeylet.key, tfLoanDefault));
            BEAST_EXPECT(!getLoanDefaultFreezeExemptAccounts(*env.current(), *jt.stx));
            env.enableFeature(fixCleanup3_4_0);
        }

        // tfLoanDefault, amendment enabled, but the referenced Loan doesn't
        // exist (reusing the broker's own ID as a bogus LoanID, same trick
        // testInvalidLoanManage-style tests use elsewhere in this suite).
        {
            auto const jt = env.jt(manage(lender, brokerKeylet.key, tfLoanDefault));
            BEAST_EXPECT(!getLoanDefaultFreezeExemptAccounts(*env.current(), *jt.stx));
        }

        // tfLoanDefault, amendment enabled, Loan/LoanBroker/Vault all exist:
        // resolves the issuer, broker, vault accounts, and the vault's asset.
        {
            auto const jt = env.jt(manage(lender, loanKeylet.key, tfLoanDefault));
            auto const result = getLoanDefaultFreezeExemptAccounts(*env.current(), *jt.stx);
            auto const brokerSle = env.le(brokerKeylet);
            auto const vaultSle = env.le(vaultKeylet);
            BEAST_EXPECT(result);
            BEAST_EXPECT(brokerSle);
            BEAST_EXPECT(vaultSle);
            if (result && brokerSle && vaultSle)
            {
                BEAST_EXPECT(result->issuer == vaultSle->at(sfAsset).getIssuer());
                BEAST_EXPECT(result->broker == brokerSle->at(sfAccount));
                BEAST_EXPECT(result->vault == vaultSle->at(sfAccount));
                BEAST_EXPECT(result->asset == vaultSle->at(sfAsset));
            }
        }
    }

    // fitsAtLoanScale at each asset's limit. An XRP loan that large would need the whole XRP
    // supply, so the XRP limit is only checked here.
    void
    testFitsAtLoanScale()
    {
        testcase("fitsAtLoanScale");
        using namespace jtx;

        Account const issuer{"issuer"};
        Asset const xrp{xrpIssue()};
        Asset const iou{issuer["USD"].asset()};
        Asset const mpt{MPTIssue{makeMptID(1, issuer.id())}};

        Number const xrpMax{kInitialXrp.drops()};
        BEAST_EXPECT(fitsAtLoanScale(xrp, xrpMax, 0));
        BEAST_EXPECT(!fitsAtLoanScale(xrp, xrpMax + Number{1}, 0));

        // A Number mantissa holds at most kMaxMpTokenAmount, so the next value it can show above
        // it is 10 more.
        Number const mptMax{static_cast<std::int64_t>(kMaxMpTokenAmount)};
        BEAST_EXPECT(fitsAtLoanScale(mpt, mptMax, 0));
        BEAST_EXPECT(!fitsAtLoanScale(mpt, mptMax + Number{10}, 0));

        BEAST_EXPECT(fitsAtLoanScale(iou, Number{99'999'999'999'999'99LL, -2}, -2));
        BEAST_EXPECT(!fitsAtLoanScale(iou, Number{1, 14}, -2));
        BEAST_EXPECT(fitsAtLoanScale(iou, Number{9'999'999'999'999'999LL, 0}, 0));
        BEAST_EXPECT(!fitsAtLoanScale(iou, Number{1, 16}, 0));
    }

    void
    testScheduledValue()
    {
        testcase("scheduledValue");

        using namespace jtx;

        Env const env{*this};
        Account const issuer{"issuer"};
        Asset const iou = PrettyAsset{issuer["USD"]}.raw();
        Asset const mpt = MPTIssue{makeMptID(1, issuer.id())};
        Asset const xrp = xrpIssue();
        Number const rate{1, -3};
        Number const zeroRate{0};

        // No payments left: the scheduled value is 0.
        for (auto const& asset : {iou, mpt, xrp})
        {
            BEAST_EXPECT(
                (scheduledValue(asset, Number{1'234'567, -6}, rate, 0, 0) == beast::kZero));
            BEAST_EXPECT(
                (scheduledValue(asset, Number{1'234'567, -6}, zeroRate, 0, 0) == beast::kZero));
        }

        // One unit.
        BEAST_EXPECT((scheduledValue(iou, Number{1, -2}, rate, 1, -2) == Number{1, -2}));
        BEAST_EXPECT((scheduledValue(mpt, Number{1}, rate, 1, 0) == Number{1}));
        BEAST_EXPECT((scheduledValue(xrp, Number{1}, rate, 1, 0) == Number{1}));

        // With interest the value is rounded up to the next unit.
        BEAST_EXPECT(
            (scheduledValue(iou, Number{1'234'567'891, -9}, rate, 1, -2) == Number{124, -2}));
        BEAST_EXPECT(
            (scheduledValue(iou, Number{1'234'567'891, -9}, rate, 3, -2) == Number{371, -2}));
        BEAST_EXPECT((scheduledValue(mpt, Number{101, -1}, rate, 3, 0) == Number{31}));
        BEAST_EXPECT((scheduledValue(xrp, Number{101, -1}, rate, 3, 0) == Number{31}));
        // An exact multiple of a unit is not rounded up.
        BEAST_EXPECT((scheduledValue(iou, Number{25, -1}, rate, 2, 0) == Number{5}));

        // Without interest the value is rounded to nearest, with ties to even.
        BEAST_EXPECT((scheduledValue(iou, Number{101, -1}, zeroRate, 3, 0) == Number{30}));
        BEAST_EXPECT((scheduledValue(mpt, Number{101, -1}, zeroRate, 3, 0) == Number{30}));
        BEAST_EXPECT((scheduledValue(iou, Number{25, -1}, zeroRate, 1, 0) == Number{2}));
        BEAST_EXPECT((scheduledValue(iou, Number{25, -1}, zeroRate, 3, 0) == Number{8}));
        BEAST_EXPECT((scheduledValue(mpt, Number{25, -1}, zeroRate, 1, 0) == Number{2}));
        BEAST_EXPECT((scheduledValue(mpt, Number{25, -1}, zeroRate, 3, 0) == Number{8}));

        // The largest MPT amount: 1,317,624,576,693,539,401 x 7 = 2^63 - 1.
        BEAST_EXPECT(
            (scheduledValue(mpt, Number{1'317'624'576'693'539'401}, rate, 7, 0) ==
             Number{kMaxMpTokenAmount}));
        BEAST_EXPECT(
            (scheduledValue(mpt, Number{1'317'624'576'693'539'401}, zeroRate, 7, 0) ==
             Number{kMaxMpTokenAmount}));

        // An IOU total just below and at 10^(16 + LoanScale).
        BEAST_EXPECT(
            (scheduledValue(iou, Number{9'999'999'999'999'999, -3}, rate, 1, -2) == Number{1, 13}));
        BEAST_EXPECT(
            (scheduledValue(iou, Number{9'999'999'999'999'990, -3}, rate, 1, -2) ==
             Number{999'999'999'999'999, -2}));
        BEAST_EXPECT((
            scheduledValue(iou, Number{1'000'000'000'000'000, -3}, rate, 10, -2) == Number{1, 13}));

        // LoanSet stores exactly the scheduled value with every payment left.
        struct LoanCase
        {
            Asset asset;
            Number principal;
            TenthBips32 interestRate;
            std::uint32_t paymentsRemaining;
            std::int32_t minimumScale;
        };
        std::vector<LoanCase> const loans{
            {
                .asset = iou,
                .principal = Number{190'623, -3},
                .interestRate = TenthBips32{12'000},
                .paymentsRemaining = 36,
                .minimumScale = -8,
            },
            {
                .asset = iou,
                .principal = Number{1'001},
                .interestRate = TenthBips32{0},
                .paymentsRemaining = 10,
                .minimumScale = 0,
            },
            {
                .asset = mpt,
                .principal = Number{3'000'000'000'000'000'003},
                .interestRate = TenthBips32{10'000},
                .paymentsRemaining = 12,
                .minimumScale = 0,
            },
        };
        for (auto const& loan : loans)
        {
            std::uint32_t const paymentInterval = 30 * 24 * 60 * 60;
            auto const properties = computeLoanProperties(
                env.current()->rules(),
                loan.asset,
                loan.principal,
                loan.interestRate,
                paymentInterval,
                loan.paymentsRemaining,
                TenthBips32{0},
                loan.minimumScale);
            BEAST_EXPECT(
                scheduledValue(
                    loan.asset,
                    properties.periodicPayment,
                    loanPeriodicRate(loan.interestRate, paymentInterval),
                    loan.paymentsRemaining,
                    properties.loanScale) == properties.loanState.valueOutstanding);
        }
    }

    void
    run() override
    {
        testScheduledValue();
        testTryOverpaymentNoInterestNoFee();
        testTryOverpaymentNoInterestOverpaymentFee();
        testTryOverpaymentLoanInterestNoOverpaymentFees();
        testTryOverpaymentLoanInterestOverpaymentInterest();
        testTryOverpaymentLoanInterestFeeOverpaymentInterestNoFee();
        testTryOverpaymentLoanInterestFeeOverpaymentInterestFee();

        testComputeFullPaymentInterest();
        testComputeFullPaymentInterestRounding();
        testTenthBipsOfValueDownward();
        testLoanAccruedInterest();
        testLoanLatePaymentInterest();
        testLoanPeriodicPayment();
        testLoanPrincipalFromPeriodicPayment();
        testLoanPrincipalFromPeriodicPaymentNearZeroRate();
        testComputePaymentFactor();
        testComputePowerMinusOne();
        testComputePowerMinusOneHybrid();
        testComputeTheoreticalLoanStateNearZeroRate();
        testComputePaymentFactorNearZeroRate();
        testComputePaymentFactorGating();
        testComputePaymentComponentsPrincipalCap();
        testComputePaymentFactorWithoutCleanup320();
        testScheduleSweep();
        testZeroRateLoanValueIsPrincipal();
        testComputeOverpaymentComponents();
        testComputeInterestAndFeeParts();
        testComputeManagementFee();
        testCanApplyToBrokerCover();

        testInstantRecognitionLoanOriginationDeltas();
        testCashBasisLoanOriginationDeltas();
        testInstantRecognitionLoanOriginationExceedsVaultMaximum();
        testInstantRecognitionLoanVaultExposure();
        testCashBasisLoanVaultExposure();
        testLoanPaymentDeltas();
        testLoanOriginationDeltasDispatcher();
        testLoanOriginationExceedsVaultMaximumDispatcher();
        testLoanVaultExposureDispatcher();
        testLoanPaymentDeltasDispatcher();

        testLoanDefaultFreezeExemptAccounts();
        testFitsAtLoanScale();
    }
};

BEAST_DEFINE_TESTSUITE(LendingHelpers, app, xrpl);

}  // namespace xrpl::test
