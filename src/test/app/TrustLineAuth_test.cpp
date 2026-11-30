#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/flags.h>
#include <test/jtx/pay.h>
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

    void
    testEmptyLineReceive(FeatureBitset features)
    {
        using namespace jtx;
        testcase("unauthorized empty line cannot receive");

        Env env{*this, features};
        env.fund(XRP(1000), a1_, g1_);
        env(fset(g1_, asfRequireAuth));
        env.close();
        // a1 opens the line; g1 never authorizes it.
        env.trust(usd_(10000), a1_);
        env.close();

        // Pre-fixCleanup3_6_0 the retriable terNO_AUTH leaves a dry path;
        // post-fixCleanup3_6_0 the refusal is a final tecNO_AUTH.
        env(pay(g1_, a1_, usd_(5)),
            Ter(features[fixCleanup3_6_0] ? TER{tecNO_AUTH} : TER{tecPATH_DRY}));
        env.close();
        BEAST_EXPECT(env.balance(a1_, usd_) == usd_(0));

        // Authorization repairs it either way.
        env(trust(g1_, usd_(0), a1_, tfSetfAuth));
        env.close();
        env(pay(g1_, a1_, usd_(5)));
        env.close();
        BEAST_EXPECT(env.balance(a1_, usd_) == usd_(5));
    }

    void
    testZeroCrossing(FeatureBitset features)
    {
        using namespace jtx;
        testcase("payment crossing zero cannot create an unauthorized balance");

        Env env{*this, features};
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
            env(pay(g1_, a1_, usd_(1)), Ter(tecNO_AUTH));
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
        env(pay(a1_, a2_, usd_(5)), Ter(tecNO_AUTH));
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
        env(pay(g1_, a2_, usd_(1)), Ter(tecNO_AUTH));
        env.close();
        BEAST_EXPECT(env.balance(a2_, usd_) == usd_(0));
    }

public:
    void
    run() override
    {
        using namespace jtx;
        auto const all = testableAmendments();

        testEmptyLineReceive(all);
        testEmptyLineReceive(all - fixCleanup3_6_0);
        testZeroCrossing(all);
        testZeroCrossing(all - fixCleanup3_6_0);
        testLegacyEndToEnd(all);
    }
};

BEAST_DEFINE_TESTSUITE(TrustLineAuth, app, xrpl);

}  // namespace xrpl::test
