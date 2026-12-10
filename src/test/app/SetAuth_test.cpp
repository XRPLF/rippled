
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>

#include <string>

namespace xrpl::test {

struct SetAuth_test : public beast::unit_test::Suite
{
    // Set just the tfSetfAuth flag on a trust line
    // If the trust line does not exist, then it should
    // be created under the new rules.
    static json::Value
    auth(jtx::Account const& account, jtx::Account const& dest, std::string const& currency)
    {
        using namespace jtx;
        json::Value jv;
        jv[jss::Account] = account.human();
        jv[jss::LimitAmount] =
            STAmount(Issue{toCurrency(currency), dest}).getJson(JsonOptions::Values::None);
        jv[jss::TransactionType] = jss::TrustSet;
        jv[jss::Flags] = tfSetfAuth;
        return jv;
    }

    void
    testAuth(FeatureBitset features)
    {
        using namespace jtx;
        auto const gw = Account("gw");
        auto const usd = gw["USD"];

        Env env(*this, features);

        env.fund(XRP(100000), "alice", "bob", gw);
        env(fset(gw, asfRequireAuth));
        env.close();
        env(auth(gw, "alice", "USD"));
        BEAST_EXPECT(env.le(keylet::trustLine(Account("alice").id(), gw.id(), usd.currency)));
        env(trust("alice", usd(1000)));
        env(trust("bob", usd(1000)));
        env(pay(gw, "alice", usd(100)));
        env(pay(gw, "bob", usd(100)),
            Ter(tecPATH_DRY));  // Should be terNO_AUTH
        env(pay("alice", "bob", usd(50)),
            Ter(tecPATH_DRY));  // Should be terNO_AUTH
    }

    // gw requires auth and never authorizes holder, but holds 5 of holder's
    // USD on their shared line, which holder could issue because holder
    // requires no authorization. A payment from gw to holder therefore first
    // redeems those 5 and would then issue gw's own USD to the unauthorized
    // holder.
    static void
    setupIssuerHoldsHolderIOU(jtx::Env& env, jtx::Account const& gw, jtx::Account const& holder)
    {
        using namespace jtx;
        env.fund(XRP(1000), holder, gw);
        env(fset(gw, asfRequireAuth));
        env.close();
        env(trust(gw, holder["USD"](1000)));
        env(trust(holder, gw["USD"](1000)));
        env.close();
        env(pay(holder, gw, holder["USD"](5)));
        env.close();
    }

    void
    testZeroCrossing(FeatureBitset features)
    {
        using namespace jtx;
        testcase("payment crossing zero cannot create an unauthorized balance");

        Account const g1{"G1"};
        Account const a1{"A1"};
        IOU const usd = g1["USD"];
        Env env{*this, features};
        setupIssuerHoldsHolderIOU(env, g1, a1);

        if (features[fixCleanup3_6_0])
        {
            // Post-fixCleanup3_6_0: only the 5 redeemable units can flow, so a
            // full payment of 10 fails without touching the balance.
            env(pay(g1, a1, usd(10)), Ter(tecPATH_PARTIAL));
            env.close();

            // A redeem within what g1 holds needs no authorization.
            env(pay(g1, a1, usd(3)));
            env.close();
            BEAST_EXPECT(env.balance(a1, usd) == usd(-2));

            // A partial payment delivers the other 2 and stops at zero.
            env(pay(g1, a1, usd(10)), Txflags(tfPartialPayment));
            env.close();
            BEAST_EXPECT(env.balance(a1, usd) == usd(0));

            // Nothing is left to redeem, so this is a plain receive, which the
            // empty unauthorized line refuses.
            env(pay(g1, a1, usd(1)), Ter(tecPATH_DRY));
            env.close();

            // Both the empty-line check and the gate read the RequireAuth flag
            // at payment time, so clearing the flag lets the line receive at once.
            env(fclear(g1, asfRequireAuth));
            env.close();
            env(pay(g1, a1, usd(10)));
            env.close();
            BEAST_EXPECT(env.balance(a1, usd) == usd(10));
        }
        else
        {
            // Pre-fixCleanup3_6_0: the payment crosses zero and leaves the
            // unauthorized a1 holding 5 USD.
            env(pay(g1, a1, usd(10)));
            env.close();
            BEAST_EXPECT(env.balance(a1, usd) == usd(5));
        }
    }

    void
    testUnauthorizedBalanceCannotGrow(FeatureBitset features)
    {
        using namespace jtx;
        testcase("unauthorized account in the middle of a path cannot receive more");

        Account const g1{"G1"};
        Account const a1{"A1"};
        Account const a2{"A2"};
        Account const bob{"bob"};
        IOU const usd = g1["USD"];

        // Before the amendment, a2 crosses zero and ends up holding 10 of g1's
        // USD without authorization. a1 is authorized and holds 100. The
        // amendment is enabled afterwards only for the post-amendment run.
        Env env{*this, features - fixCleanup3_6_0};
        setupIssuerHoldsHolderIOU(env, g1, a2);
        env.fund(XRP(1000), a1, bob);
        env.close();
        env(trust(a1, usd(1000)));
        env(trust(g1, usd(0), a1, tfSetfAuth));
        env(trust(bob, a2["USD"](100)));
        env.close();
        env(pay(g1, a1, usd(100)));
        env(pay(g1, a2, usd(15)));
        env.close();
        BEAST_EXPECT(env.balance(a2, usd) == usd(10));

        bool const gateBlocksIssue = features[fixCleanup3_6_0];
        if (gateBlocksIssue)
            env.enableFeature(fixCleanup3_6_0);
        env.close();

        // The strand is a1 -> g1 -> a2 -> bob. The g1 -> a2 step in the middle
        // would add to a2's unauthorized balance.
        env(pay(a1, bob, a2["USD"](5)),
            Sendmax(usd(5)),
            Ter(gateBlocksIssue ? TER{tecPATH_PARTIAL} : TER{tesSUCCESS}));
        env.close();
        BEAST_EXPECT(env.balance(a2, usd) == usd(gateBlocksIssue ? 10 : 15));
        BEAST_EXPECT(env.balance(bob, a2["USD"]) == a2["USD"](gateBlocksIssue ? 0 : 5));

        // RequireAuth governs holding, not sending: a2 can still spend the
        // balance and return the rest to the issuer.
        env(pay(a2, a1, usd(4)));
        env.close();
        env(pay(a2, g1, usd(gateBlocksIssue ? 6 : 11)));
        env.close();
        BEAST_EXPECT(env.balance(a2, usd) == usd(0));
    }

    void
    run() override
    {
        using namespace jtx;
        auto const sa = testableAmendments();
        testAuth(sa - featurePermissionedDEX);
        testAuth(sa);
        for (FeatureBitset const features : {sa, sa - fixCleanup3_6_0})
        {
            testZeroCrossing(features);
            testUnauthorizedBalanceCannotGrow(features);
        }
    }
};

BEAST_DEFINE_TESTSUITE(SetAuth, app, xrpl);

}  // namespace xrpl::test
