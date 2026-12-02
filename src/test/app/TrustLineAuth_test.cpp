#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/ter.h>
#include <test/jtx/token.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <string>

namespace xrpl::test {

// The payment engine's authorization gate used to fire only on an empty trust
// line. An unauthorized line that already carried a balance could keep
// receiving, and a payment crossing zero could create such a balance
// (XRPLF/rippled issue #5450). Post fixCleanup3_6_0 an unauthorized line can
// be redeemed but never credited. These tests pin both eras.
class TrustLineAuth_test : public beast::unit_test::Suite
{
    jtx::Account const g1_{"G1"};
    jtx::Account const a1_{"A1"};
    jtx::Account const a2_{"A2"};
    jtx::IOU const usd_ = g1_["USD"];

    // Leaves g1 holding 5 of a1's USD on a line g1 never authorizes, so a
    // payment from g1 to a1 first redeems and would then issue.
    void
    setupIssuerHoldsHolderIou(jtx::Env& env) const
    {
        using namespace jtx;
        env.fund(XRP(1000), a1_, g1_);
        env(fset(g1_, asfRequireAuth));
        env.close();
        // Both sides extend trust for USD on the one shared line; g1
        // never authorizes a1.
        env(trust(g1_, a1_["USD"](1000)));
        env(trust(a1_, usd_(1000)));
        env.close();
        // a1 issues 5 USD to g1. a1 requires no authorization, so the
        // shared line now carries a balance in g1's favor.
        env(pay(a1_, g1_, a1_["USD"](5)));
        env.close();
    }

    void
    testZeroCrossing(FeatureBitset features)
    {
        using namespace jtx;
        testcase("payment crossing zero cannot create an unauthorized balance");

        Env env{*this, features};
        setupIssuerHoldsHolderIou(env);
        // g1 pays 10 USD: 5 redeem what g1 holds, the other 5 would make
        // the unauthorized a1 a holder of g1's IOU.
        if (features[fixCleanup3_6_0])
        {
            // Post-fixCleanup3_6_0: only the 5 redeemable units flow, so the
            // payment comes up short and fails without touching the balance.
            env(pay(g1_, a1_, usd_(10)), Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(-5));

            // Redeeming exactly what g1 holds drains the line to zero.
            env(pay(g1_, a1_, usd_(5)));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(0));

            // Nothing is left to redeem, so this is a plain receive.
            env(pay(g1_, a1_, usd_(1)), Ter(tecPATH_DRY));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(0));
        }
        else
        {
            // Pre-fixCleanup3_6_0: the payment crosses zero and leaves the
            // unauthorized a1 holding 5 USD.
            env(pay(g1_, a1_, usd_(10)));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(5));
        }
    }

    void
    testLegacyEndToEnd(FeatureBitset features)
    {
        using namespace jtx;
        testcase("legacy unauthorized balance end to end");

        // Pre-amendment, with the NFT authorization gap still open.
        Env env{*this, features - fixEnforceNFTokenTrustlineV2 - fixCleanup3_6_0};
        env.fund(XRP(10000), g1_, a1_, a2_);
        env(fset(g1_, asfRequireAuth));
        env.close();
        env(trust(a1_, usd_(10000)));
        env(trust(g1_, usd_(0), a1_, tfSetfAuth));
        env(pay(g1_, a1_, usd_(1000)));
        env(trust(a2_, usd_(10000)));
        env.close();

        // a2 sells an NFT to the authorized a1 for USD and ends up holding
        // 10 USD without authorization.
        uint256 const nftID = token::getNextID(env, a2_, 0u, tfTransferable);
        env(token::mint(a2_, 0), Txflags(tfTransferable));
        env.close();
        uint256 const sellIdx = keylet::nftokenOffer(a2_, SeqProxy::rawSequence(env.seq(a2_))).key;
        env(token::createOffer(a2_, nftID, usd_(10)), Txflags(tfSellNFToken));
        env.close();
        env(token::acceptSellOffer(a1_, sellIdx));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));

        // The amendment activates with the legacy balance in place.
        env.enableFeature(fixCleanup3_6_0);
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));

        // The line cannot grow: a nonzero balance no longer exempts it.
        env(pay(a1_, a2_, usd_(5)), Ter(tecPATH_PARTIAL));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));

        // RequireAuth governs holding, not sending: the legacy balance stays spendable.
        env(pay(a2_, a1_, usd_(4)));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(6));

        // Returning the rest to the issuer drains the line for good.
        env(pay(a2_, g1_, usd_(6)));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(0));

        // At zero it is an ordinary unauthorized line: nothing comes back.
        env(pay(g1_, a2_, usd_(1)), Ter(tecPATH_DRY));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(0));
    }

    void
    testMutualRequireAuth(FeatureBitset features, bool gaIsLow)
    {
        using namespace jtx;
        testcase(
            std::string("both gateways require auth, ") +
            (gaIsLow ? "authorizing gateway is low account"
                     : "authorizing gateway is high account"));

        // The issuer's auth flag sits on the low or the high side of the line
        // depending on how the two AccountIDs sort, so run both orderings.
        Account const gx{"GX"};
        Account const gy{"GY"};
        bool const xIsLow = gx.id() < gy.id();
        Account const& ga = (xIsLow == gaIsLow) ? gx : gy;
        Account const& gb = (xIsLow == gaIsLow) ? gy : gx;
        BEAST_EXPECT((ga.id() < gb.id()) == gaIsLow);

        Env env{*this, features};
        env.fund(XRP(10000), ga, gb);
        env.close();
        env(fset(ga, asfRequireAuth));
        env(fset(gb, asfRequireAuth));
        env.close();

        // ga authorizes gb to hold ga's USD. gb never authorizes ga, so the
        // flag ga set on the shared line does not let ga hold gb's USD.
        env(trust(ga, gb["USD"](1000), tfSetfAuth));
        env(trust(gb, ga["USD"](1000)));
        env.close();
        env(pay(ga, gb, ga["USD"](10)));
        env.close();
        BEAST_EXPECT(env.balance(gb, ga["USD"]) == ga["USD"](10));

        // gb pays 15 of its own USD: 10 redeem what gb holds, the other 5
        // would make the unauthorized ga a holder of gb's USD.
        if (features[fixCleanup3_6_0])
        {
            // Post-fixCleanup3_6_0: only the redeemable part can flow.
            env(pay(gb, ga, gb["USD"](15)), Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(env.balance(gb, ga["USD"]) == ga["USD"](10));

            env(pay(gb, ga, gb["USD"](10)));
            env.close();
            BEAST_EXPECT(env.balance(gb, ga["USD"]) == ga["USD"](0));

            // Once gb sets its own flag, ga may hold gb's USD.
            env(trust(gb, ga["USD"](1000), tfSetfAuth));
            env.close();
            env(pay(gb, ga, gb["USD"](10)));
            env.close();
            BEAST_EXPECT(env.balance(ga, gb["USD"]) == gb["USD"](10));
        }
        else
        {
            // Pre-fixCleanup3_6_0: the payment crosses zero.
            env(pay(gb, ga, gb["USD"](15)));
            env.close();
            BEAST_EXPECT(env.balance(ga, gb["USD"]) == gb["USD"](5));
        }
    }

    void
    testClearRequireAuth(FeatureBitset features)
    {
        using namespace jtx;
        testcase("clearing RequireAuth lets an unauthorized line receive");

        Env env{*this, features};
        setupIssuerHoldsHolderIou(env);

        // While g1 requires auth, the payment cannot cross zero.
        env(pay(g1_, a1_, usd_(10)), Ter(tecPATH_PARTIAL));
        env.close();

        // The gate reads the issuer's RequireAuth flag at payment time, so
        // clearing it lifts the gate at once.
        env(fclear(g1_, asfRequireAuth));
        env.close();
        env(pay(g1_, a1_, usd_(10)));
        env.close();
        BEAST_EXPECT(env.balance(a1_, usd_) == usd_(5));
    }

    void
    testRippleThroughUnauthorized(FeatureBitset features)
    {
        using namespace jtx;
        testcase("unauthorized intermediary in the middle of a path");

        // Build a2's unauthorized balance before the amendment, by crossing
        // zero, then run the payment in the era under test.
        Env env{*this, features - fixCleanup3_6_0};
        Account const bob{"bob"};
        env.fund(XRP(10000), g1_, a1_, a2_, bob);
        env(fset(g1_, asfRequireAuth));
        env.close();
        env(trust(a1_, usd_(1000)));
        env(trust(g1_, usd_(0), a1_, tfSetfAuth));
        env.close();
        env(pay(g1_, a1_, usd_(100)));
        env(trust(g1_, a2_["USD"](1000)));
        env(trust(a2_, usd_(1000)));
        env.close();
        env(pay(a2_, g1_, a2_["USD"](5)));
        env.close();
        env(pay(g1_, a2_, usd_(15)));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));

        if (features[fixCleanup3_6_0])
        {
            env.enableFeature(fixCleanup3_6_0);
            env.close();
        }
        env(trust(bob, a2_["USD"](100)));
        env.close();

        // The strand is a1 -> g1 -> a2 -> bob. The g1 -> a2 step in the middle
        // would add to a2's unauthorized balance.
        if (features[fixCleanup3_6_0])
        {
            // Post-fixCleanup3_6_0: the middle step goes dry.
            env(pay(a1_, bob, a2_["USD"](5)), Sendmax(usd_(5)), Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));
            BEAST_EXPECT(env.balance(bob, a2_["USD"]) == a2_["USD"](0));
        }
        else
        {
            // Pre-fixCleanup3_6_0: a2's unauthorized balance grows.
            env(pay(a1_, bob, a2_["USD"](5)), Sendmax(usd_(5)));
            env.close();
            BEAST_EXPECT(env.balance(a2_, usd_) == usd_(15));
            BEAST_EXPECT(env.balance(bob, a2_["USD"]) == a2_["USD"](5));
        }
    }

    void
    testPartialPayment(FeatureBitset features)
    {
        using namespace jtx;
        testcase("partial payment delivers only the redeemable amount");

        Env env{*this, features};
        setupIssuerHoldsHolderIou(env);

        // Post-fixCleanup3_6_0: the payment delivers the 5 it can redeem and
        // stops at zero instead of failing.
        env(pay(g1_, a1_, usd_(10)), Txflags(tfPartialPayment));
        env.close();
        BEAST_EXPECT(env.balance(a1_, usd_) == usd_(0));
    }

public:
    void
    run() override
    {
        using namespace jtx;
        auto const all = testableAmendments();

        testZeroCrossing(all);
        testZeroCrossing(all - fixCleanup3_6_0);
        testLegacyEndToEnd(all);
        for (bool const gaIsLow : {true, false})
        {
            testMutualRequireAuth(all, gaIsLow);
            testMutualRequireAuth(all - fixCleanup3_6_0, gaIsLow);
        }
        testClearRequireAuth(all);
        testRippleThroughUnauthorized(all);
        testRippleThroughUnauthorized(all - fixCleanup3_6_0);
        testPartialPayment(all);
    }
};

BEAST_DEFINE_TESTSUITE(TrustLineAuth, app, xrpl);

}  // namespace xrpl::test
