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

    // g1 requires auth and never authorizes a1, but holds 5 of a1's USD on
    // their shared line, which a1 could issue because a1 requires no
    // authorization. A payment from g1 to a1 therefore first redeems those 5
    // and would then issue g1's own USD to the unauthorized a1.
    void
    setupIssuerHoldsHolderIou(jtx::Env& env) const
    {
        using namespace jtx;
        env.fund(XRP(1000), a1_, g1_);
        env(fset(g1_, asfRequireAuth));
        env.close();
        env(trust(g1_, a1_["USD"](1000)));
        env(trust(a1_, usd_(1000)));
        env.close();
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

        if (features[fixCleanup3_6_0])
        {
            // Post-fixCleanup3_6_0: only the 5 redeemable units can flow, so a
            // full payment of 10 fails without touching the balance.
            env(pay(g1_, a1_, usd_(10)), Ter(tecPATH_PARTIAL));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(-5));

            // A partial payment delivers those 5 and stops at zero.
            env(pay(g1_, a1_, usd_(10)), Txflags(tfPartialPayment));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(0));

            // Nothing is left to redeem, so this is a plain receive, which the
            // empty unauthorized line refuses.
            env(pay(g1_, a1_, usd_(1)), Ter(tecPATH_DRY));
            env.close();

            // Both the empty-line check and the gate read the RequireAuth flag
            // at payment time, so clearing the flag lets the line receive at once.
            env(fclear(g1_, asfRequireAuth));
            env.close();
            env(pay(g1_, a1_, usd_(10)));
            env.close();
            BEAST_EXPECT(env.balance(a1_, usd_) == usd_(10));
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
            std::string("both gateways require auth, authorizing gateway is ") +
            (gaIsLow ? "low" : "high"));

        // Each gateway's auth flag sits on the low or the high side of the
        // line depending on how the AccountIDs sort, so run both orderings.
        Account const gx{"GX"};
        Account const gy{"GY"};
        bool const swap = (gx.id() < gy.id()) != gaIsLow;
        Account const& ga = swap ? gy : gx;
        Account const& gb = swap ? gx : gy;
        BEAST_EXPECT((ga.id() < gb.id()) == gaIsLow);
        IOU const usdA = ga["USD"];
        IOU const usdB = gb["USD"];

        Env env{*this, features};
        env.fund(XRP(10000), ga, gb);
        env(fset(ga, asfRequireAuth));
        env(fset(gb, asfRequireAuth));
        env.close();

        // ga authorizes gb to hold ga's USD, but gb never authorizes ga.
        env(trust(ga, usdB(1000), tfSetfAuth));
        env(trust(gb, usdA(1000)));
        env.close();
        env(pay(ga, gb, usdA(10)));
        env.close();

        // gb pays 15 of its own USD: 10 redeem what gb holds, and the other 5
        // would make ga a holder of gb's USD. The flag ga set on the line does
        // not authorize that.
        bool const gateBlocksIssue = features[fixCleanup3_6_0];
        env(pay(gb, ga, usdB(15)), Ter(gateBlocksIssue ? TER{tecPATH_PARTIAL} : TER{tesSUCCESS}));
        env.close();
        BEAST_EXPECT(env.balance(ga, usdB) == usdB(gateBlocksIssue ? -10 : 5));

        if (gateBlocksIssue)
        {
            // Post-fixCleanup3_6_0: once gb sets its own flag, the same
            // payment succeeds.
            env(trust(gb, usdA(1000), tfSetfAuth));
            env.close();
            env(pay(gb, ga, usdB(15)));
            env.close();
            BEAST_EXPECT(env.balance(ga, usdB) == usdB(5));
        }
    }

    void
    testRippleThroughUnauthorized(FeatureBitset features)
    {
        using namespace jtx;
        testcase("unauthorized intermediary in the middle of a path");

        // Before the amendment, a2 crosses zero and ends up holding 10 of g1's
        // USD without authorization. a1 is authorized and holds 100. The
        // amendment is enabled afterwards only for the post-amendment run.
        Env env{*this, features - fixCleanup3_6_0};
        Account const bob{"bob"};
        env.fund(XRP(10000), g1_, a1_, a2_, bob);
        env(fset(g1_, asfRequireAuth));
        env.close();
        env(trust(a1_, usd_(1000)));
        env(trust(g1_, usd_(0), a1_, tfSetfAuth));
        env(trust(g1_, a2_["USD"](1000)));
        env(trust(a2_, usd_(1000)));
        env(trust(bob, a2_["USD"](100)));
        env.close();
        env(pay(g1_, a1_, usd_(100)));
        env(pay(a2_, g1_, a2_["USD"](5)));
        env.close();
        env(pay(g1_, a2_, usd_(15)));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(10));

        bool const gateBlocksIssue = features[fixCleanup3_6_0];
        if (gateBlocksIssue)
            env.enableFeature(fixCleanup3_6_0);
        env.close();

        // The strand is a1 -> g1 -> a2 -> bob. The g1 -> a2 step in the middle
        // would add to a2's unauthorized balance.
        env(pay(a1_, bob, a2_["USD"](5)),
            Sendmax(usd_(5)),
            Ter(gateBlocksIssue ? TER{tecPATH_PARTIAL} : TER{tesSUCCESS}));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(gateBlocksIssue ? 10 : 15));
        BEAST_EXPECT(env.balance(bob, a2_["USD"]) == a2_["USD"](gateBlocksIssue ? 0 : 5));
    }

public:
    void
    run() override
    {
        using namespace jtx;
        auto const all = testableAmendments();

        for (FeatureBitset const features : {all, all - fixCleanup3_6_0})
        {
            testZeroCrossing(features);
            testMutualRequireAuth(features, true);
            testMutualRequireAuth(features, false);
            testRippleThroughUnauthorized(features);
        }
        testLegacyEndToEnd(all);
    }
};

BEAST_DEFINE_TESTSUITE(TrustLineAuth, app, xrpl);

}  // namespace xrpl::test
