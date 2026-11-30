#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/hash/uhash.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Zero.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>

#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_set>

namespace xrpl {

class Quality_test : public beast::unit_test::Suite
{
public:
    // Create a raw, non-integral amount from mantissa and exponent
    STAmount static raw(std::uint64_t mantissa, int exponent)
    {
        return STAmount(Issue{Currency(3), AccountID(3)}, mantissa, exponent);
    }

    template <class Integer>
    static STAmount
    amount(Integer integer)
        requires(std::is_signed_v<Integer>)
    {
        static_assert(std::is_integral_v<Integer>);
        return STAmount(integer, false);
    }

    template <class Integer>
    static STAmount
    amount(Integer integer)
        requires(!std::is_signed_v<Integer>)
    {
        static_assert(std::is_integral_v<Integer>);
        if (integer < 0)
            return STAmount(-integer, true);
        return STAmount(integer, false);
    }

    template <class In, class Out>
    static Amounts
    amounts(In in, Out out)
    {
        return Amounts(amount(in), amount(out));
    }

    // One row per call: quality (qIn/qOut), offer (in/out), limit, and the
    // expected clamped offer.
    struct CeilCase
    {
        int qIn, qOut, in, out, limit, expectIn, expectOut;
    };

    template <class Fn>
    void
    runCeil(char const* name, Fn ceil, std::initializer_list<CeilCase> cases)
    {
        testcase(name);
        for (auto const& c : cases)
        {
            Quality const q(amounts(c.qIn, c.qOut));
            auto const actual = ceil(q, amounts(c.in, c.out), amount(c.limit));
            BEAST_EXPECTS(
                actual == amounts(c.expectIn, c.expectOut),
                "q=" + std::to_string(c.qIn) + "/" + std::to_string(c.qOut) +
                    " offer=" + std::to_string(c.in) + "/" + std::to_string(c.out) +
                    " limit=" + std::to_string(c.limit));
        }
    }

    void
    testCeilIn()
    {
        runCeil(
            "ceil_in",
            [](Quality const& q, Amounts const& a, STAmount const& l) { return q.ceilIn(a, l); },
            {
                {.qIn = 1, .qOut = 1, .in = 1, .out = 1, .limit = 1, .expectIn = 1, .expectOut = 1},
                {
                    .qIn = 1,
                    .qOut = 1,
                    .in = 10,
                    .out = 10,
                    .limit = 5,
                    .expectIn = 5,
                    .expectOut = 5,
                },
                {
                    .qIn = 1,
                    .qOut = 1,
                    .in = 5,
                    .out = 5,
                    .limit = 10,
                    .expectIn = 5,
                    .expectOut = 5,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 40,
                    .expectIn = 40,
                    .expectOut = 80,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 20,
                    .expectIn = 20,
                    .expectOut = 40,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 60,
                    .expectIn = 40,
                    .expectOut = 80,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 20,
                    .expectIn = 20,
                    .expectOut = 10,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 40,
                    .expectIn = 40,
                    .expectOut = 20,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 50,
                    .expectIn = 40,
                    .expectOut = 20,
                },
            });
    }

    void
    testCeilOut()
    {
        runCeil(
            "ceil_out",
            [](Quality const& q, Amounts const& a, STAmount const& l) { return q.ceilOut(a, l); },
            {
                {.qIn = 1, .qOut = 1, .in = 1, .out = 1, .limit = 1, .expectIn = 1, .expectOut = 1},
                {
                    .qIn = 1,
                    .qOut = 1,
                    .in = 10,
                    .out = 10,
                    .limit = 5,
                    .expectIn = 5,
                    .expectOut = 5,
                },
                {
                    .qIn = 1,
                    .qOut = 1,
                    .in = 10,
                    .out = 10,
                    .limit = 20,
                    .expectIn = 10,
                    .expectOut = 10,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 40,
                    .expectIn = 20,
                    .expectOut = 40,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 80,
                    .expectIn = 40,
                    .expectOut = 80,
                },
                {
                    .qIn = 1,
                    .qOut = 2,
                    .in = 40,
                    .out = 80,
                    .limit = 100,
                    .expectIn = 40,
                    .expectOut = 80,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 20,
                    .expectIn = 40,
                    .expectOut = 20,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 40,
                    .expectIn = 40,
                    .expectOut = 20,
                },
                {
                    .qIn = 2,
                    .qOut = 1,
                    .in = 40,
                    .out = 20,
                    .limit = 10,
                    .expectIn = 20,
                    .expectOut = 10,
                },
            });
    }

    void
    testRaw()
    {
        testcase("raw");

        {
            Quality const q(0x5d048191fb9130daull);  // 126836389.7680090
            Amounts const value(
                amount(349469768),                             // 349.469768 XRP
                raw(2755280000000000ull, -15));                // 2.75528
            STAmount const limit(raw(4131113916555555, -16));  // .4131113916555555
            Amounts const result(q.ceilOut(value, limit));
            BEAST_EXPECT(result.in != beast::kZero);
        }
    }

    void
    testCeilOutClampNative()
    {
        testcase("ceil out clamp native");

        STAmount const in{XRPAmount{static_cast<std::int64_t>(STAmount::kMaxNativeN)}};
        Amounts const value(in, raw(9'999'999'999'999'995ull, -15));
        STAmount const limit(raw(9'999'999'999'999'994ull, -15));
        Quality const q(value);

        auto const rules = [](bool const fix) {
            // Rules keeps a reference to the presets set, so use static
            // storage here rather than a local temporary.
            static std::unordered_set<UInt256, beast::Uhash<>> const kNoFeatures;
            static std::unordered_set<UInt256, beast::Uhash<>> const kFixFeatures{fixCleanup3_5_0};
            return Rules{fix ? kFixFeatures : kNoFeatures};
        };

        auto const ceilOuts = std::array{
            std::function<Amounts()>{[&] { return q.ceilOut(value, limit); }},
            std::function<Amounts()>{[&] { return q.ceilOutStrict(value, limit, false); }},
            std::function<Amounts()>{[&] { return q.ceilOutStrict(value, limit, true); }},
        };

        for (auto const& ceilOut : ceilOuts)
        {
            {
                CurrentTransactionRulesGuard const rg(rules(false));
                bool threw = false;
                try
                {
                    (void)ceilOut();
                }
                catch (std::runtime_error const&)
                {
                    threw = true;
                }
                BEAST_EXPECT(threw);
            }

            {
                CurrentTransactionRulesGuard const rg(rules(true));
                Amounts const result = ceilOut();
                BEAST_EXPECT(result.in == in);
                BEAST_EXPECT(result.out == limit);
            }

            // Outside a transaction (e.g. pathfinding) the fix applies.
            {
                Amounts const result = ceilOut();
                BEAST_EXPECT(result.in == in);
                BEAST_EXPECT(result.out == limit);
            }
        }
    }

    void
    testRound()
    {
        testcase("round");

        Quality const q(0x59148191fb913522ull);  // 57719.63525051682
        BEAST_EXPECT(q.round(3).rate().getText() == "57800");
        BEAST_EXPECT(q.round(4).rate().getText() == "57720");
        BEAST_EXPECT(q.round(5).rate().getText() == "57720");
        BEAST_EXPECT(q.round(6).rate().getText() == "57719.7");
        BEAST_EXPECT(q.round(7).rate().getText() == "57719.64");
        BEAST_EXPECT(q.round(8).rate().getText() == "57719.636");
        BEAST_EXPECT(q.round(9).rate().getText() == "57719.6353");
        BEAST_EXPECT(q.round(10).rate().getText() == "57719.63526");
        BEAST_EXPECT(q.round(11).rate().getText() == "57719.635251");
        BEAST_EXPECT(q.round(12).rate().getText() == "57719.6352506");
        BEAST_EXPECT(q.round(13).rate().getText() == "57719.63525052");
        BEAST_EXPECT(q.round(14).rate().getText() == "57719.635250517");
        BEAST_EXPECT(q.round(15).rate().getText() == "57719.6352505169");
        BEAST_EXPECT(q.round(16).rate().getText() == "57719.63525051682");
    }

    void
    testComparisons()
    {
        testcase("comparisons");

        STAmount const amount1(noIssue(), 231);
        STAmount const amount2(noIssue(), 462);
        STAmount const amount3(noIssue(), 924);

        Quality const q11(Amounts(amount1, amount1));
        Quality const q12(Amounts(amount1, amount2));
        Quality const q13(Amounts(amount1, amount3));
        Quality const q21(Amounts(amount2, amount1));
        Quality const q31(Amounts(amount3, amount1));

        BEAST_EXPECT(q11 == q11);
        BEAST_EXPECT(q11 < q12);
        BEAST_EXPECT(q12 < q13);
        BEAST_EXPECT(q31 < q21);
        BEAST_EXPECT(q21 < q11);
        BEAST_EXPECT(q11 >= q11);
        BEAST_EXPECT(q12 >= q11);
        BEAST_EXPECT(q13 >= q12);
        BEAST_EXPECT(q21 >= q31);
        BEAST_EXPECT(q11 >= q21);
        BEAST_EXPECT(q12 > q11);
        BEAST_EXPECT(q13 > q12);
        BEAST_EXPECT(q21 > q31);
        BEAST_EXPECT(q11 > q21);
        BEAST_EXPECT(q11 <= q11);
        BEAST_EXPECT(q11 <= q12);
        BEAST_EXPECT(q12 <= q13);
        BEAST_EXPECT(q31 <= q21);
        BEAST_EXPECT(q21 <= q11);
        BEAST_EXPECT(q31 != q21);
    }

    void
    testComposition()
    {
        testcase("composition");

        STAmount const amount1(noIssue(), 231);
        STAmount const amount2(noIssue(), 462);
        STAmount const amount3(noIssue(), 924);

        Quality const q11(Amounts(amount1, amount1));
        Quality const q12(Amounts(amount1, amount2));
        Quality const q13(Amounts(amount1, amount3));
        Quality const q21(Amounts(amount2, amount1));
        Quality const q31(Amounts(amount3, amount1));

        BEAST_EXPECT(composedQuality(q12, q21) == q11);

        Quality const q1331(composedQuality(q13, q31));
        Quality const q3113(composedQuality(q31, q13));

        BEAST_EXPECT(q1331 == q3113);
        BEAST_EXPECT(q1331 == q11);
    }

    void
    testOperations()
    {
        testcase("operations");

        Quality const q11(Amounts(STAmount(noIssue(), 731), STAmount(noIssue(), 731)));

        Quality qa(q11);
        Quality qb(q11);

        BEAST_EXPECT(qa == qb);
        BEAST_EXPECT(++qa != q11);
        BEAST_EXPECT(qa != qb);
        BEAST_EXPECT(--qb != q11);
        BEAST_EXPECT(qa != qb);
        BEAST_EXPECT(qb < qa);
        BEAST_EXPECT(qb++ < qa);
        BEAST_EXPECT(qb++ < qa);
        BEAST_EXPECT(qb++ == qa);
        BEAST_EXPECT(qa < qb);
    }
    void
    run() override
    {
        testComparisons();
        testComposition();
        testOperations();
        testCeilIn();
        testCeilOut();
        testRaw();
        testCeilOutClampNative();
        testRound();
    }
};

BEAST_DEFINE_TESTSUITE(Quality, protocol, xrpl);

}  // namespace xrpl
