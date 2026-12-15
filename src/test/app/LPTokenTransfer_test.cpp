#include <test/jtx/AMM.h>
#include <test/jtx/AMMTest.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/check.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>  // IWYU pragma: keep
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/ter.h>
#include <test/jtx/token.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/ledger/OpenView.h>
#include <xrpl/ledger/View.h>
#include <xrpl/ledger/helpers/TokenHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/IOUAmount.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>

#include <cstdint>
#include <memory>
#include <optional>

namespace xrpl::test {

class LPTokenTransfer_test : public jtx::AMMTest
{
    void
    testDirectStep(FeatureBitset features)
    {
        testcase("DirectStep");

        using namespace jtx;
        Env env{*this, features};
        fund(env, gw_, {alice_}, {USD(20'000), BTC(0.5)}, Fund::All);
        env.close();

        AMM ammAlice(env, alice_, USD(20'000), BTC(0.5));
        BEAST_EXPECT(ammAlice.expectBalances(USD(20'000), BTC(0.5), IOUAmount{100, 0}));

        fund(env, gw_, {carol_}, {USD(4'000), BTC(1)}, Fund::Acct);
        ammAlice.deposit(carol_, 10);
        BEAST_EXPECT(ammAlice.expectBalances(USD(22'000), BTC(0.55), IOUAmount{110, 0}));

        fund(env, gw_, {bob_}, {USD(4'000), BTC(1)}, Fund::Acct);
        ammAlice.deposit(bob_, 10);
        BEAST_EXPECT(ammAlice.expectBalances(USD(24'000), BTC(0.60), IOUAmount{120, 0}));

        auto const lpIssue = ammAlice.lptIssue();
        env.trust(STAmount{lpIssue, 500}, alice_);
        env.trust(STAmount{lpIssue, 500}, bob_);
        env.trust(STAmount{lpIssue, 500}, carol_);
        env.close();

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // bob_ can still send lptoken to carol_ even though carol_'s USD is
        // frozen, regardless of whether fixFrozenLPTokenTransfer is enabled or
        // not
        // Note: Deep freeze is not considered for LPToken transfer
        env(pay(bob_, carol_, STAmount{lpIssue, 5}));
        env.close();

        // cannot transfer to an amm account
        env(pay(carol_, lpIssue.getIssuer(), STAmount{lpIssue, 5}), Ter(tecNO_PERMISSION));
        env.close();

        if (features[fixFrozenLPTokenTransfer])
        {
            // carol_ is frozen on USD and therefore can't send lptoken to bob_
            env(pay(carol_, bob_, STAmount{lpIssue, 5}), Ter(tecPATH_DRY));
        }
        else
        {
            // carol_ can still send lptoken with frozen USD
            env(pay(carol_, bob_, STAmount{lpIssue, 5}));
        }
    }

    void
    testBookStep(FeatureBitset features)
    {
        testcase("BookStep");

        using namespace jtx;
        Env env{*this, features};

        fund(env, gw_, {alice_, bob_, carol_}, {USD(10'000), EUR(10'000)}, Fund::All);
        AMM ammAlice(env, alice_, USD(10'000), EUR(10'000));
        ammAlice.deposit(carol_, 1'000);
        ammAlice.deposit(bob_, 1'000);

        auto const lpIssue = ammAlice.lptIssue();

        // carols creates an offer to sell lptoken
        env(offer(carol_, XRP(10), STAmount{lpIssue, 10}), Txflags(tfPassive));
        env.close();
        BEAST_EXPECT(expectOffers(env, carol_, 1));

        env.trust(STAmount{lpIssue, 1'000'000'000}, alice_);
        env.trust(STAmount{lpIssue, 1'000'000'000}, bob_);
        env.trust(STAmount{lpIssue, 1'000'000'000}, carol_);
        env.close();

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // exercises alice_'s ability to consume carol_'s offer to sell lptoken
        // when carol_'s USD is frozen pre/post fixFrozenLPTokenTransfer
        // amendment
        if (features[fixFrozenLPTokenTransfer])
        {
            // with fixFrozenLPTokenTransfer, alice_ fails to consume carol_'s
            // offer since carol_'s USD is frozen
            env(pay(alice_, bob_, STAmount{lpIssue, 10}),
                Txflags(tfPartialPayment),
                Sendmax(XRP(10)),
                Ter(tecPATH_DRY));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 1));

            // gateway unfreezes carol_'s USD
            env(trust(gw_, carol_["USD"](1'000'000'000), tfClearFreeze));
            env.close();

            // alice_ successfully consumes carol_'s offer
            env(pay(alice_, bob_, STAmount{lpIssue, 10}),
                Txflags(tfPartialPayment),
                Sendmax(XRP(10)));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 0));
        }
        else
        {
            // without fixFrozenLPTokenTransfer, alice_ can consume carol_'s offer
            // even when carol_'s USD is frozen
            env(pay(alice_, bob_, STAmount{lpIssue, 10}),
                Txflags(tfPartialPayment),
                Sendmax(XRP(10)));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 0));
        }

        // make sure carol_'s USD is not frozen
        env(trust(gw_, carol_["USD"](1'000'000'000), tfClearFreeze));
        env.close();

        // ensure that carol_'s offer to buy lptoken can be consumed by alice_
        // even when carol_'s USD is frozen
        {
            // carol_ creates an offer to buy lptoken
            env(offer(carol_, STAmount{lpIssue, 10}, XRP(10)), Txflags(tfPassive));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 1));

            // gateway freezes carol_'s USD
            env(trust(gw_, carol_["USD"](0), tfSetFreeze));
            env.close();

            // alice_ successfully consumes carol_'s offer
            env(pay(alice_, bob_, XRP(10)),
                Txflags(tfPartialPayment),
                Sendmax(STAmount{lpIssue, 10}));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 0));
        }
    }

    void
    testOfferCreation(FeatureBitset features)
    {
        testcase("Create offer");

        using namespace jtx;
        Env env{*this, features};

        fund(env, gw_, {alice_, bob_, carol_}, {USD(10'000), EUR(10'000)}, Fund::All);
        AMM ammAlice(env, alice_, USD(10'000), EUR(10'000));
        ammAlice.deposit(carol_, 1'000);
        ammAlice.deposit(bob_, 1'000);

        auto const lpIssue = ammAlice.lptIssue();

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // exercises carol_'s ability to create a new offer to sell lptoken with
        // frozen USD, before and after fixFrozenLPTokenTransfer
        if (features[fixFrozenLPTokenTransfer])
        {
            // with fixFrozenLPTokenTransfer, carol_ can't create an offer to
            // sell lptoken when one of the assets is frozen

            // carol_ can't create an offer to sell lptoken
            env(offer(carol_, XRP(10), STAmount{lpIssue, 10}),
                Txflags(tfPassive),
                Ter(tecUNFUNDED_OFFER));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 0));

            // gateway unfreezes carol_'s USD
            env(trust(gw_, carol_["USD"](1'000'000'000), tfClearFreeze));
            env.close();

            // carol_ can create an offer to sell lptoken after USD is unfrozen
            env(offer(carol_, XRP(10), STAmount{lpIssue, 10}), Txflags(tfPassive));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 1));
        }
        else
        {
            // without fixFrozenLPTokenTransfer, carol_ can create an offer
            env(offer(carol_, XRP(10), STAmount{lpIssue, 10}), Txflags(tfPassive));
            env.close();
            BEAST_EXPECT(expectOffers(env, carol_, 1));
        }

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // carol_ can create offer to buy lptoken even if USD is frozen
        env(offer(carol_, STAmount{lpIssue, 10}, XRP(5)), Txflags(tfPassive));
        env.close();
        BEAST_EXPECT(expectOffers(env, carol_, 2));
    }

    void
    testOfferCrossing(FeatureBitset features)
    {
        testcase("Offer crossing");

        using namespace jtx;
        Env env{*this, features};

        // Offer crossing with two AMM LPTokens.
        fund(env, gw_, {alice_, carol_}, {USD(10'000)}, Fund::All);
        AMM ammAlice1(env, alice_, XRP(10'000), USD(10'000));
        ammAlice1.deposit(carol_, 10'000'000);

        fund(env, gw_, {alice_, carol_}, {EUR(10'000)}, Fund::TokenOnly);
        AMM ammAlice2(env, alice_, XRP(10'000), EUR(10'000));
        ammAlice2.deposit(carol_, 10'000'000);
        auto const token1 = ammAlice1.lptIssue();
        auto const token2 = ammAlice2.lptIssue();

        // carol_ creates offer
        env(offer(carol_, STAmount{token2, 100}, STAmount{token1, 100}));
        env.close();
        BEAST_EXPECT(expectOffers(env, carol_, 1));

        // gateway freezes carol_'s USD, carol_'s token1 should be frozen as well
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // alice_ creates an offer which exhibits different behavior on offer
        // crossing depending on if fixFrozenLPTokenTransfer is enabled
        env(offer(alice_, STAmount{token1, 100}, STAmount{token2, 100}));
        env.close();

        // exercises carol_'s offer's ability to cross with alice_'s offer when
        // carol_'s USD is frozen, before and after fixFrozenLPTokenTransfer
        if (features[fixFrozenLPTokenTransfer])
        {
            // with fixFrozenLPTokenTransfer enabled, alice_'s offer can no
            // longer cross with carol_'s offer
            BEAST_EXPECT(
                expectHolding(env, alice_, STAmount{token1, 10'000'000}) &&
                expectHolding(env, alice_, STAmount{token2, 10'000'000}));
            BEAST_EXPECT(
                expectHolding(env, carol_, STAmount{token2, 10'000'000}) &&
                expectHolding(env, carol_, STAmount{token1, 10'000'000}));
            BEAST_EXPECT(expectOffers(env, alice_, 1) && expectOffers(env, carol_, 0));
        }
        else
        {
            // alice_'s offer still crosses with carol_'s offer despite carol_'s
            // token1 is frozen
            BEAST_EXPECT(
                expectHolding(env, alice_, STAmount{token1, 10'000'100}) &&
                expectHolding(env, alice_, STAmount{token2, 9'999'900}));
            BEAST_EXPECT(
                expectHolding(env, carol_, STAmount{token2, 10'000'100}) &&
                expectHolding(env, carol_, STAmount{token1, 9'999'900}));
            BEAST_EXPECT(expectOffers(env, alice_, 0) && expectOffers(env, carol_, 0));
        }
    }

    void
    testCheck(FeatureBitset features)
    {
        testcase("Check");

        using namespace jtx;
        Env env{*this, features};

        fund(env, gw_, {alice_, bob_, carol_}, {USD(10'000), EUR(10'000)}, Fund::All);
        AMM ammAlice(env, alice_, USD(10'000), EUR(10'000));
        ammAlice.deposit(carol_, 1'000);
        ammAlice.deposit(bob_, 1'000);

        auto const lpIssue = ammAlice.lptIssue();

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // carol_ can always create a check with lptoken that has frozen
        // token
        UInt256 const carolChkId{keylet::check(carol_, SeqProxy::rawSequence(env.seq(carol_))).key};
        env(check::create(carol_, bob_, STAmount{lpIssue, 10}));
        env.close();

        // with fixFrozenLPTokenTransfer enabled, bob_ fails to cash the check
        if (features[fixFrozenLPTokenTransfer])
        {
            env(check::cash(bob_, carolChkId, STAmount{lpIssue, 10}), Ter(tecPATH_PARTIAL));
        }
        else
        {
            env(check::cash(bob_, carolChkId, STAmount{lpIssue, 10}));
        }

        env.close();

        // bob_ creates a check
        UInt256 const bobChkId{keylet::check(bob_, SeqProxy::rawSequence(env.seq(bob_))).key};
        env(check::create(bob_, carol_, STAmount{lpIssue, 10}));
        env.close();

        // carol_ cashes the bob_'s check. Even though carol_ is frozen, she can
        // still receive LPToken
        env(check::cash(carol_, bobChkId, STAmount{lpIssue, 10}));
        env.close();
    }

    void
    testNFTOffers(FeatureBitset features)
    {
        testcase("NFT Offers");
        using namespace test::jtx;

        Env env{*this, features};

        // Setup AMM
        fund(env, gw_, {alice_, bob_, carol_}, {USD(10'000), EUR(10'000)}, Fund::All);
        AMM ammAlice(env, alice_, USD(10'000), EUR(10'000));
        ammAlice.deposit(carol_, 1'000);
        ammAlice.deposit(bob_, 1'000);

        auto const lpIssue = ammAlice.lptIssue();

        // bob_ mints a nft
        UInt256 const nftID{token::getNextID(env, bob_, 0u, tfTransferable)};
        env(token::mint(bob_, 0), Txflags(tfTransferable));
        env.close();

        // bob_ creates a sell offer for lptoken
        UInt256 const sellOfferIndex =
            keylet::nftokenOffer(bob_, SeqProxy::rawSequence(env.seq(bob_))).key;
        env(token::createOffer(bob_, nftID, STAmount{lpIssue, 10}), Txflags(tfSellNFToken));
        env.close();

        // gateway freezes carol_'s USD
        env(trust(gw_, carol_["USD"](0), tfSetFreeze));
        env.close();

        // exercises one's ability to transfer NFT using lptoken when one of the
        // assets is frozen
        if (features[fixFrozenLPTokenTransfer])
        {
            // with fixFrozenLPTokenTransfer, freezing USD will prevent buy/sell
            // offers with lptokens from being created/accepted

            // carol_ fails to accept bob_'s offer with lptoken because carol_'s
            // USD is frozen
            env(token::acceptSellOffer(carol_, sellOfferIndex), Ter(tecINSUFFICIENT_FUNDS));
            env.close();

            // gateway unfreezes carol_'s USD
            env(trust(gw_, carol_["USD"](1'000'000), tfClearFreeze));
            env.close();

            // carol_ can now accept the offer and own the nft
            env(token::acceptSellOffer(carol_, sellOfferIndex));
            env.close();

            // gateway freezes bob_'s USD
            env(trust(gw_, bob_["USD"](0), tfSetFreeze));
            env.close();

            // bob_ fails to create a buy offer with lptoken for carol_'s nft
            // since bob_'s USD is frozen
            env(token::createOffer(bob_, nftID, STAmount{lpIssue, 10}),
                token::Owner(carol_),
                Ter(tecUNFUNDED_OFFER));
            env.close();

            // gateway unfreezes bob_'s USD
            env(trust(gw_, bob_["USD"](1'000'000), tfClearFreeze));
            env.close();

            // bob_ can now create a buy offer
            env(token::createOffer(bob_, nftID, STAmount{lpIssue, 10}), token::Owner(carol_));
            env.close();
        }
        else
        {
            // without fixFrozenLPTokenTransfer, freezing USD will still allow
            // buy/sell offers to be created/accepted with lptoken

            // carol_ can still accept bob_'s offer despite carol_'s USD is frozen
            env(token::acceptSellOffer(carol_, sellOfferIndex));
            env.close();

            // gateway freezes bob_'s USD
            env(trust(gw_, bob_["USD"](0), tfSetFreeze));
            env.close();

            // bob_ creates a buy offer with lptoken despite bob_'s USD is frozen
            UInt256 const buyOfferIndex =
                keylet::nftokenOffer(bob_, SeqProxy::rawSequence(env.seq(bob_))).key;
            env(token::createOffer(bob_, nftID, STAmount{lpIssue, 10}), token::Owner(carol_));
            env.close();

            // carol_ accepts bob_'s offer
            env(token::acceptBuyOffer(carol_, buyOfferIndex));
            env.close();
        }
    }

    void
    testMPTCanTransferDirectStep(FeatureBitset features)
    {
        testcase("MPT CanTransfer DirectStep");

        using namespace jtx;

        // An MPT can only be an AMM pool asset once featureMPTokensV2 is
        // enabled, so this behavior is only meaningful when V2 is present, and
        // is independent of fixFrozenLPTokenTransfer.
        if (!features[featureMPTokensV2])
            return;

        // gw issues an MPT used as one of the AMM pool assets. gw (the MPT
        // issuer) seeds the pool and hands LP tokens to alice. Transferring LP
        // tokens between two non-issuer holders is only permitted when the
        // pool MPT allows transfers (lsfMPTCanTransfer); issuer-involving
        // transfers are always permitted. The check fires on the redeem step
        // against the AMM account via canTransferLPToken().
        auto const testLPTokenTransfer = [&](std::uint32_t mptFlags, bool poolXrpToBtc) {
            Env env{*this, features};
            env.fund(XRP(30'000), gw_, alice_, bob_);
            env.close();

            // gw is the MPT issuer, so it may seed the pool regardless of
            // whether the MPT permits third-party transfers.
            MPT const btc = MPTTester(
                {.env = env, .issuer = gw_, .holders = {alice_}, .pay = 1'000, .flags = mptFlags});

            auto const asset1 = poolXrpToBtc ? XRP(10'000) : btc(10'000);
            auto const asset2 = poolXrpToBtc ? btc(10'000) : XRP(10'000);
            AMM const amm(env, gw_, asset1, asset2);
            auto const lpIssue = amm.lptIssue();

            env.trust(STAmount{lpIssue, 100'000}, alice_);
            env.trust(STAmount{lpIssue, 100'000}, bob_);
            env.close();

            // Issuer-involving LP token transfer is always allowed (gw is the
            // pool MPT's issuer), even when the MPT lacks CanTransfer.
            env(pay(gw_, alice_, STAmount{lpIssue, 1'000}));
            env.close();

            // Transfer between two non-issuer holders is allowed only if the
            // pool MPT has CanTransfer set; otherwise the redeem step against
            // the AMM account blocks it with tecNO_AUTH.
            if ((mptFlags & tfMPTCanTransfer) != 0u)
            {
                env(pay(alice_, bob_, STAmount{lpIssue, 100}));
            }
            else
            {
                env(pay(alice_, bob_, STAmount{lpIssue, 100}), Ter(tecNO_AUTH));
            }
            env.close();
        };

        // Pool MPT without CanTransfer blocks third-party LP token transfers.
        testLPTokenTransfer(tfMPTCanTrade, true);
        testLPTokenTransfer(tfMPTCanTrade, false);

        // Pool MPT with CanTransfer allows them.
        testLPTokenTransfer(tfMPTCanTrade | tfMPTCanTransfer, true);
        testLPTokenTransfer(tfMPTCanTrade | tfMPTCanTransfer, false);
    }

    void
    testMPTCanTransferOffer(FeatureBitset features)
    {
        testcase("MPT CanTransfer Offer");

        using namespace jtx;

        if (!features[featureMPTokensV2])
            return;

        // Parity with frozen LP tokens for the order book: a non-transferable
        // pool MPT makes the LP token un-spendable (canTransferLPToken zeroes
        // the spendable balance in accountHolds, just as isLPTokenFrozen does),
        // so an offer to sell it cannot be funded - the same tecUNFUNDED_OFFER
        // outcome as freezing a pool asset (see testOfferCreation).
        auto const testLPTokenTransfer = [&](std::uint32_t mptFlags, bool poolXrpToBtc) {
            Env env{*this, features};
            env.fund(XRP(30'000), gw_, carol_);
            env.close();

            MPT const btc = MPTTester(
                {.env = env, .issuer = gw_, .holders = {carol_}, .pay = 1'000, .flags = mptFlags});

            auto const asset1 = poolXrpToBtc ? XRP(10'000) : btc(10'000);
            auto const asset2 = poolXrpToBtc ? btc(10'000) : XRP(10'000);
            AMM const amm(env, gw_, asset1, asset2);
            auto const lpIssue = amm.lptIssue();

            env.trust(STAmount{lpIssue, 100'000}, carol_);
            env.close();

            // gw (the pool MPT issuer) seeds carol_ with LP tokens; issuer
            // involving transfers are always allowed.
            env(pay(gw_, carol_, STAmount{lpIssue, 1'000}));
            env.close();

            // carol_ tries to create an offer to sell the LP token.
            if ((mptFlags & tfMPTCanTransfer) != 0u)
            {
                env(offer(carol_, XRP(10), STAmount{lpIssue, 10}), Txflags(tfPassive));
                env.close();
                BEAST_EXPECT(expectOffers(env, carol_, 1));
            }
            else
            {
                // Non-transferable pool MPT => LP token un-spendable => the
                // sell offer is unfunded, just as if a pool asset were frozen.
                env(offer(carol_, XRP(10), STAmount{lpIssue, 10}),
                    Txflags(tfPassive),
                    Ter(tecUNFUNDED_OFFER));
                env.close();
                BEAST_EXPECT(expectOffers(env, carol_, 0));
            }
        };

        // Pool MPT without CanTransfer: LP token sell offer is unfunded.
        testLPTokenTransfer(tfMPTCanTrade, true);
        testLPTokenTransfer(tfMPTCanTrade, false);

        // Pool MPT with CanTransfer: LP token sell offer is created.
        testLPTokenTransfer(tfMPTCanTrade | tfMPTCanTransfer, true);
        testLPTokenTransfer(tfMPTCanTrade | tfMPTCanTransfer, false);
    }

    // A USD/eur2 pool where only gw2's eur2 requires authorization. With
    // restrictedFirst the pool is eur2/USD, so eur2 is sfAsset.
    jtx::AMM
    setupRequireAuthPool(
        jtx::Env& env,
        jtx::Account const& gw2,
        jtx::IOU const& eur2,
        bool restrictedFirst = false)
    {
        using namespace jtx;
        fund(env, gw_, {alice_, bob_, carol_}, {USD(20'000)}, Fund::All);
        env.fund(XRP(30'000), gw2);
        env(fset(gw2, asfRequireAuth));
        env.close();

        env(trust(gw2, eur2(0), alice_, tfSetfAuth));
        env.trust(eur2(20'000), alice_);
        env.close();
        env(pay(gw2, alice_, eur2(10'000)));
        env.close();

        if (restrictedFirst)
            return AMM(env, alice_, eur2(10'000), USD(10'000));
        return AMM(env, alice_, USD(10'000), eur2(10'000));
    }

    // Lets @p holder hold the LPToken of a setupRequireAuthPool pool: gw2
    // authorizes its eur2 line, and it opens eur2 and LPToken lines.
    static void
    authorizeForPool(
        jtx::Env& env,
        jtx::Account const& gw2,
        jtx::IOU const& eur2,
        Issue const& lpIssue,
        jtx::Account const& holder)
    {
        env(jtx::trust(gw2, eur2(0), holder, tfSetfAuth));
        env.trust(eur2(100), holder);
        env.trust(STAmount{lpIssue, 1'000'000}, holder);
        env.close();
    }

    // alice_ rests an offer for twice @p wants against twice @p gives, and
    // bob_ takes half of it while she is still authorized for eur2. She then
    // deletes her empty eur2 line and bob_ tries to take the rest: under
    // fixCleanup3_5_0 the offer stream removes her offer and bob_'s rests.
    void
    crossThenRevokeEur2(
        jtx::Env& env,
        FeatureBitset features,
        jtx::Account const& gw2,
        jtx::IOU const& eur2,
        Issue const& lpIssue,
        STAmount const& wants,
        STAmount const& gives)
    {
        using namespace jtx;
        authorizeForPool(env, gw2, eur2, lpIssue, bob_);
        env(pay(alice_, bob_, wants + wants + wants));
        env.close();

        auto const bobHolds = [&] {
            return accountHolds(
                *env.current(),
                bob_,
                gives.asset(),
                FreezeHandling::IgnoreFreeze,
                AuthHandling::IgnoreAuth,
                env.journal);
        };
        auto const start = bobHolds();
        env(offer(alice_, wants + wants, gives + gives));
        env.close();

        // While alice_ is authorized, neither side of the book stops the cross.
        env(offer(bob_, gives, wants));
        env.close();
        BEAST_EXPECT(bobHolds() == start + gives);
        BEAST_EXPECT(expectOffers(env, alice_, 1) && expectOffers(env, bob_, 0));

        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));

        env(offer(bob_, gives, wants));
        env.close();
        BEAST_EXPECT(expectOffers(env, alice_, 0));
        if (features[fixCleanup3_5_0])
        {
            BEAST_EXPECT(expectOffers(env, bob_, 1));
            BEAST_EXPECT(bobHolds() == start + gives);
        }
        else
        {
            BEAST_EXPECT(expectOffers(env, bob_, 0));
            BEAST_EXPECT(bobHolds() == start + gives + gives);
        }
    }

    void
    testRequireAuthPayment(FeatureBitset features)
    {
        testcase("RequireAuth payment");

        using namespace jtx;
        // Both pool-asset positions, so each requireAuth branch of
        // checkLPTokenAuthorization rejects at least once.
        for (bool const restrictedFirst : {false, true})
        {
            Env env{*this, features};
            Account const gw2{"gw2"};
            auto const eur2 = gw2["EUR"];
            AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2, restrictedFirst);
            auto const lpIssue = ammAlice.lptIssue();

            env.trust(STAmount{lpIssue, 1'000'000}, bob_);
            env.close();

            if (features[fixCleanup3_5_0])
            {
                // bob_ has no eur2 trust line at all.
                env(pay(alice_, bob_, STAmount{lpIssue, 100}), Ter(tecNO_LINE));
                env.close();

                // An unauthorized eur2 line is not enough.
                env.trust(eur2(100), bob_);
                env.close();
                env(pay(alice_, bob_, STAmount{lpIssue, 100}), Ter(tecNO_AUTH));
                env.close();

                // A check is cashed through the same payment engine.
                uint256 const chkId{
                    keylet::check(alice_, SeqProxy::rawSequence(env.seq(alice_))).key};
                env(check::create(alice_, bob_, STAmount{lpIssue, 100}));
                env.close();
                env(check::cash(bob_, chkId, STAmount{lpIssue, 100}), Ter(tecNO_AUTH));
                env.close();

                // Once gw2 authorizes bob_ he may hold both pool assets, so the
                // transfer settles.
                env(trust(gw2, eur2(0), bob_, tfSetfAuth));
                env.close();
            }

            env(pay(alice_, bob_, STAmount{lpIssue, 100}));
            env.close();
            BEAST_EXPECT(expectHolding(env, bob_, STAmount{lpIssue, 100}));
        }
    }

    // A payment that gives an LPToken is blocked too once the sender is no
    // longer authorized for a pool asset, as the offer stream removes such an
    // owner's offer.
    void
    testRequireAuthDivestPayment(FeatureBitset features)
    {
        testcase("RequireAuth divest payment");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();
        auto const lp = [&](int v) { return STAmount{lpIssue, v}; };

        // bob_ is authorized for eur2, so he may take the LPToken.
        authorizeForPool(env, gw2, eur2, lpIssue, bob_);

        // alice_ deletes her eur2 line, empty because all of it is pooled.
        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));

        if (features[fixCleanup3_5_0])
        {
            env(pay(alice_, bob_, lp(100)), Ter(tecNO_LINE));
            env.close();
        }
        else
        {
            env(pay(alice_, bob_, lp(100)));
            env.close();
            BEAST_EXPECT(expectHolding(env, bob_, lp(100)));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'900, 0}));
        }
    }

    void
    testRequireAuthOffer(FeatureBitset features)
    {
        testcase("RequireAuth offer");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();

        env.trust(STAmount{lpIssue, 1'000'000}, bob_);
        env.trust(eur2(100), bob_);
        env.close();

        if (features[fixCleanup3_5_0])
        {
            // bob_ has an unauthorized eur2 line, so the offer is rejected up front.
            env(offer(bob_, STAmount{lpIssue, 100}, XRP(100)), Ter(tecNO_AUTH));
            env.close();

            // carol_ has no eur2 line at all.
            env(offer(carol_, STAmount{lpIssue, 100}, XRP(100)), Ter(tecNO_LINE));
            env.close();
        }
        else
        {
            env(offer(bob_, STAmount{lpIssue, 100}, XRP(100)));
            env.close();
            BEAST_EXPECT(expectOffers(env, bob_, 1));

            // Once the amendment activates, the offer stream removes the resting offer.
            env.enableFeature(fixCleanup3_5_0);
            env.close();

            env(offer(alice_, XRP(100), STAmount{lpIssue, 100}));
            env.close();
            BEAST_EXPECT(expectOffers(env, bob_, 0));
            BEAST_EXPECT(expectOffers(env, alice_, 1));
            BEAST_EXPECT(expectHolding(env, bob_, STAmount{lpIssue, 0}));
        }
    }

    // An offer that gives an LPToken is removed too once its owner is no
    // longer authorized for a pool asset, as an unauthorized IOU line's funds
    // count as zero.
    void
    testRequireAuthSellOffer(FeatureBitset features)
    {
        testcase("RequireAuth sell offer");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();
        auto const lp = [&](int v) { return STAmount{lpIssue, v}; };

        // bob_ is authorized for eur2, so he may take the LPToken.
        authorizeForPool(env, gw2, eur2, lpIssue, bob_);

        // alice_ offers her LPTokens, then deletes her eur2 line, empty
        // because all of it is pooled.
        env(offer(alice_, XRP(100), lp(100)));
        env.close();
        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));
        BEAST_EXPECT(expectOffers(env, alice_, 1));

        env(offer(bob_, lp(100), XRP(100)));
        env.close();
        BEAST_EXPECT(expectOffers(env, alice_, 0));
        if (features[fixCleanup3_5_0])
        {
            // The offer stream removes alice_'s offer and bob_'s rests.
            BEAST_EXPECT(expectOffers(env, bob_, 1));
            BEAST_EXPECT(expectHolding(env, bob_, lp(0)));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{10'000, 0}));
        }
        else
        {
            BEAST_EXPECT(expectOffers(env, bob_, 0));
            BEAST_EXPECT(expectHolding(env, bob_, lp(100)));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'900, 0}));
        }
    }

    // A holder that is already unauthorized cannot sell its LPTokens into a
    // crossing bid either: the DirectStep that hands the LPToken to the AMM
    // account rejects the strand, so the offer rests uncrossed.
    void
    testRequireAuthSellOfferUnauthorized(FeatureBitset features)
    {
        testcase("RequireAuth sell offer by an unauthorized holder");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();
        auto const lp = [&](int v) { return STAmount{lpIssue, v}; };

        // bob_ is authorized for eur2, so his bid for the LPToken rests.
        authorizeForPool(env, gw2, eur2, lpIssue, bob_);
        env(offer(bob_, lp(100), XRP(100)));
        env.close();
        BEAST_EXPECT(expectOffers(env, bob_, 1));

        // alice_ deletes her eur2 line, empty because all of it is pooled,
        // before she offers her LPTokens.
        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));

        env(offer(alice_, XRP(100), lp(100)));
        env.close();
        if (features[fixCleanup3_5_0])
        {
            BEAST_EXPECT(expectOffers(env, alice_, 1));
            BEAST_EXPECT(expectOffers(env, bob_, 1));
            BEAST_EXPECT(expectHolding(env, bob_, lp(0)));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{10'000, 0}));
        }
        else
        {
            BEAST_EXPECT(expectOffers(env, alice_, 0));
            BEAST_EXPECT(expectOffers(env, bob_, 0));
            BEAST_EXPECT(expectHolding(env, bob_, lp(100)));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'900, 0}));
        }
    }

    // A hop on one of the AMM account's pool-asset lines moves no LPToken, so
    // it is not gated on the other end's pool-asset authorization.
    void
    testRequireAuthPoolAssetStep(FeatureBitset features)
    {
        testcase("RequireAuth pool-asset step through the AMM account");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);

        // gw_ has no eur2 line, so it fails the check only for the LPToken.
        BEAST_EXPECT(
            checkLPTokenAuthorization(
                *env.current(), gw_.id(), Issue{USD.currency, ammAlice.ammAccount()}) ==
            tesSUCCESS);
        BEAST_EXPECT(
            checkLPTokenAuthorization(*env.current(), gw_.id(), ammAlice.lptIssue()) == tecNO_LINE);

        // Without the direct path, the payment must take the gw_ -> AMM hop
        // in USD. It is dry because the AMM's line limit is zero, not because
        // gw_ lacks eur2.
        env(pay(gw_, bob_, USD(10)),
            Path(ammAlice.ammAccount()),
            Txflags(tfNoRippleDirect),
            Ter(tecPATH_DRY));
        env.close();
        BEAST_EXPECT(expectHolding(env, bob_, USD(20'000)));
    }

    // The offer stream checks each book side on its own, so the eur2 pool's
    // LPToken is gated on either side of a book shared with another LPToken,
    // whose own pool requires no authorization.
    void
    testRequireAuthLPTokenLPTokenBook(FeatureBitset features)
    {
        testcase("RequireAuth LPToken/LPToken book");

        using namespace jtx;
        for (bool const aliceGivesRestricted : {true, false})
        {
            Env env{*this, features};
            Account const gw2{"gw2"};
            auto const eur2 = gw2["EUR"];
            AMM const ammRestricted = setupRequireAuthPool(env, gw2, eur2);
            AMM const ammOpen(env, alice_, XRP(10'000), USD(10'000));
            STAmount const restricted{ammRestricted.lptIssue(), 100};
            STAmount const open{ammOpen.lptIssue(), 100};

            env.trust(STAmount{ammOpen.lptIssue(), 1'000'000}, bob_);
            env.close();
            if (aliceGivesRestricted)
            {
                crossThenRevokeEur2(
                    env, features, gw2, eur2, ammRestricted.lptIssue(), open, restricted);
            }
            else
            {
                crossThenRevokeEur2(
                    env, features, gw2, eur2, ammRestricted.lptIssue(), restricted, open);
            }
        }
    }

    // The IOU side of an LPToken/IOU book is not an LPToken, so only the
    // LPToken side is gated.
    void
    testRequireAuthLPTokenIOUBook(FeatureBitset features)
    {
        testcase("RequireAuth LPToken/IOU book");

        using namespace jtx;
        for (bool const aliceGivesLPToken : {true, false})
        {
            Env env{*this, features};
            Account const gw2{"gw2"};
            auto const eur2 = gw2["EUR"];
            AMM const amm = setupRequireAuthPool(env, gw2, eur2);
            STAmount const lpt{amm.lptIssue(), 100};
            STAmount const usd = USD(100);

            if (aliceGivesLPToken)
            {
                crossThenRevokeEur2(env, features, gw2, eur2, amm.lptIssue(), usd, lpt);
            }
            else
            {
                crossThenRevokeEur2(env, features, gw2, eur2, amm.lptIssue(), lpt, usd);
            }
        }
    }

    // The MPT side of an LPToken/MPT book is never an LPToken. The LPToken
    // side is gated, and an unauthorized MPT owner's offer is still removed
    // as unfunded, with or without the amendment.
    void
    testRequireAuthLPTokenMPTBook(FeatureBitset features)
    {
        testcase("RequireAuth LPToken/MPT book");

        using namespace jtx;

        // MPTs trade on the DEX only once featureMPTokensV2 is enabled.
        if (!features[featureMPTokensV2])
            return;

        enum class Case { AliceGivesLPToken, AliceGivesMPT, MPTUnauthorized };
        for (auto const testCase :
             {Case::AliceGivesLPToken, Case::AliceGivesMPT, Case::MPTUnauthorized})
        {
            Env env{*this, features};
            Account const gw2{"gw2"};
            auto const eur2 = gw2["EUR"];
            AMM const amm = setupRequireAuthPool(env, gw2, eur2);
            MPTTester btc(env, gw_, {.holders = {alice_, bob_}, .fund = false});
            btc.create({
                .maxAmt = 1'000'000,
                .authorize = {{alice_, bob_}},
                .pay = {{{alice_, bob_}, 10'000}},
                .flags = tfMPTRequireAuth | tfMPTCanTrade | tfMPTCanTransfer,
                .authHolder = true,
            });
            STAmount const lpt{amm.lptIssue(), 100};
            STAmount const mpt = btc(100);

            if (testCase == Case::AliceGivesLPToken)
            {
                crossThenRevokeEur2(env, features, gw2, eur2, amm.lptIssue(), mpt, lpt);
                continue;
            }
            if (testCase == Case::AliceGivesMPT)
            {
                crossThenRevokeEur2(env, features, gw2, eur2, amm.lptIssue(), lpt, mpt);
                continue;
            }

            // alice_ stays authorized for eur2 but loses her MPT
            // authorization, so the owner-funds check removes her offer.
            authorizeForPool(env, gw2, eur2, amm.lptIssue(), bob_);
            env(pay(alice_, bob_, lpt + lpt));
            env.close();

            env(offer(alice_, lpt, mpt));
            env.close();
            btc.authorize({.account = gw_, .holder = alice_, .flags = tfMPTUnauthorize});

            env(offer(bob_, mpt, lpt));
            env.close();
            BEAST_EXPECT(expectOffers(env, alice_, 0) && expectOffers(env, bob_, 1));
            BEAST_EXPECT(env.balance(bob_, btc) == btc(10'000));
        }
    }

    void
    testRequireAuthNFTOffer(FeatureBitset features)
    {
        testcase("RequireAuth NFT offer");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();

        // carol_, never authorized for eur2, sells an NFT priced in the LPToken;
        // acceptance delivers LPTokens via accountSend, outside the payment engine.
        env.trust(STAmount{lpIssue, 1'000'000}, carol_);
        env.close();
        uint256 const nftID{token::getNextID(env, carol_, 0u, tfTransferable)};
        env(token::mint(carol_, 0), Txflags(tfTransferable));
        env.close();

        if (features[fixCleanup3_5_0])
        {
            // The sell offer cannot even be created.
            env(token::createOffer(carol_, nftID, STAmount{lpIssue, 10}),
                Txflags(tfSellNFToken),
                Ter(tecNO_LINE));
            env.close();

            // Authorized, the offer is created and the trade settles.
            env(trust(gw2, eur2(0), carol_, tfSetfAuth));
            env.close();
            uint256 const sellOfferIndex =
                keylet::nftokenOffer(carol_, SeqProxy::rawSequence(env.seq(carol_))).key;
            env(token::createOffer(carol_, nftID, STAmount{lpIssue, 10}), Txflags(tfSellNFToken));
            env.close();
            env(token::acceptSellOffer(alice_, sellOfferIndex));
            env.close();
        }
        else
        {
            // Pre-amendment the offer is created freely and rests.
            uint256 const sellOfferIndex =
                keylet::nftokenOffer(carol_, SeqProxy::rawSequence(env.seq(carol_))).key;
            env(token::createOffer(carol_, nftID, STAmount{lpIssue, 10}), Txflags(tfSellNFToken));
            env.close();

            // Once the amendment activates, the resting offer cannot be
            // accepted while carol_ is unauthorized.
            env.enableFeature(fixCleanup3_5_0);
            env.close();
            env(token::acceptSellOffer(alice_, sellOfferIndex), Ter(tecNO_LINE));
            env.close();

            env(trust(gw2, eur2(0), carol_, tfSetfAuth));
            env.close();
            env(token::acceptSellOffer(alice_, sellOfferIndex));
            env.close();
        }
        BEAST_EXPECT(expectHolding(env, carol_, STAmount{lpIssue, 10}));
    }

    void
    testRequireAuthBid(FeatureBitset features)
    {
        testcase("RequireAuth AMMBid");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM ammAlice = setupRequireAuthPool(env, gw2, eur2);

        // bob_ becomes an authorized LP so he can bid later.
        env(trust(gw2, eur2(0), bob_, tfSetfAuth));
        env.trust(eur2(20'000), bob_);
        env.close();
        env(pay(gw2, bob_, eur2(1'000)));
        env.close();
        ammAlice.deposit(bob_, 1'000);

        // alice_ wins the slot for 100 LPTokens, then deletes her eur2 line,
        // empty because all of it is pooled.
        env(ammAlice.bid({.account = alice_, .bidMin = 100}));
        env.close();
        BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'900, 0}));
        BEAST_EXPECT(ammAlice.getLPTokensBalance() == IOUAmount(10'900, 0));
        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));

        // bob_ outbids in the first interval, where alice_'s refund would be 95.
        env(ammAlice.bid({.account = bob_, .bidMin = 200}));
        env.close();
        BEAST_EXPECT(ammAlice.expectAuctionSlot(0, 0, IOUAmount{200, 0}));
        BEAST_EXPECT(ammAlice.expectLPTokens(bob_, IOUAmount{800, 0}));

        // The unauthorized alice_ is still refunded, with or without the
        // amendment.
        BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'995, 0}));
        BEAST_EXPECT(ammAlice.getLPTokensBalance() == IOUAmount(10'795, 0));

        if (features[fixCleanup3_5_0])
        {
            // But alice_ cannot hold the slot again herself.
            env(ammAlice.bid({.account = alice_, .bidMin = 300}), Ter(tecNO_LINE));
            env.close();
        }
        else
        {
            // The unauthorized alice_ can still win the slot back pre-amendment.
            env(ammAlice.bid({.account = alice_, .bidMin = 400}));
            env.close();
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'595, 0}));
            BEAST_EXPECT(ammAlice.expectLPTokens(bob_, IOUAmount{990, 0}));
            BEAST_EXPECT(ammAlice.getLPTokensBalance() == IOUAmount(10'585, 0));

            // Once the amendment activates, outbidding the pre-amendment
            // holder settles and still refunds her 95% of 400.
            env.enableFeature(fixCleanup3_5_0);
            env.close();
            env(ammAlice.bid({.account = bob_, .bidMin = 600}));
            env.close();
            BEAST_EXPECT(ammAlice.expectAuctionSlot(0, 0, IOUAmount{600, 0}));
            BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{9'975, 0}));
            BEAST_EXPECT(ammAlice.expectLPTokens(bob_, IOUAmount{390, 0}));
            BEAST_EXPECT(ammAlice.getLPTokensBalance() == IOUAmount(10'365, 0));
        }
    }

    // A buyer that is no longer authorized for a pool asset cannot pay for an
    // NFT with the LPToken either: not by creating a buy offer, not through a
    // resting buy offer, and not by accepting a sell offer.
    void
    testRequireAuthNFTPayer(FeatureBitset features)
    {
        testcase("RequireAuth NFT payer");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();
        auto const lp = [&](int v) { return STAmount{lpIssue, v}; };

        // carol_ is authorized for eur2, so only the payer can fail the check.
        authorizeForPool(env, gw2, eur2, lpIssue, carol_);
        uint256 const buyNft{token::getNextID(env, carol_, 0u, tfTransferable)};
        env(token::mint(carol_, 0), Txflags(tfTransferable));
        env.close();
        uint256 const sellNft{token::getNextID(env, carol_, 0u, tfTransferable)};
        env(token::mint(carol_, 0), Txflags(tfTransferable));
        env.close();

        // alice_ places a buy offer and carol_ a sell offer while alice_ is
        // still authorized; alice_ then deletes her empty eur2 line.
        uint256 const buyIdx =
            keylet::nftokenOffer(alice_, SeqProxy::rawSequence(env.seq(alice_))).key;
        env(token::createOffer(alice_, buyNft, lp(10)), token::Owner(carol_));
        env.close();
        uint256 const sellIdx =
            keylet::nftokenOffer(carol_, SeqProxy::rawSequence(env.seq(carol_))).key;
        env(token::createOffer(carol_, sellNft, lp(10)), Txflags(tfSellNFToken));
        env.close();
        env(trust(alice_, eur2(0)));
        env.close();
        BEAST_EXPECT(!env.le(keylet::trustLine(alice_.id(), eur2)));

        // Pre-amendment nothing checks the payer's authorization for the pool
        // assets, so the buy offer is created and both trades settle.
        bool const gated = features[fixCleanup3_5_0];
        auto const rejected = Ter(gated ? TER{tecNO_LINE} : TER{tesSUCCESS});
        env(token::createOffer(alice_, buyNft, lp(10)), token::Owner(carol_), rejected);
        env.close();
        env(token::acceptBuyOffer(carol_, buyIdx), rejected);
        env.close();
        env(token::acceptSellOffer(alice_, sellIdx), rejected);
        env.close();
        BEAST_EXPECT(expectHolding(env, carol_, gated ? lp(0) : lp(20)));
        BEAST_EXPECT(ammAlice.expectLPTokens(alice_, IOUAmount{gated ? 10'000 : 9'980, 0}));
    }

    // The other NFT paths that deliver an LPToken: to the NFT owner accepting
    // a buy offer, to a broker as its fee, to the minter as a transfer fee,
    // and through the sell offer NFTokenMint creates.
    void
    testRequireAuthNFTModes(FeatureBitset features)
    {
        testcase("RequireAuth NFT buy offer, broker fee, transfer fee, mint");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);
        auto const lpIssue = ammAlice.lptIssue();
        auto const lp = [&](int v) { return STAmount{lpIssue, v}; };
        bool const gated = features[fixCleanup3_5_0];
        auto const rejected = Ter(gated ? TER{tecNO_LINE} : TER{tesSUCCESS});

        // bob_ is authorized for eur2; carol_ never is. Both hold LPToken lines.
        authorizeForPool(env, gw2, eur2, lpIssue, bob_);
        env.trust(lp(1'000'000), carol_);
        env.close();

        // Buy offer: carol_ accepting alice_'s offer would receive the LPToken.
        {
            uint256 const nftID{token::getNextID(env, carol_, 0u, tfTransferable)};
            env(token::mint(carol_, 0), Txflags(tfTransferable));
            env.close();
            uint256 const buyIdx =
                keylet::nftokenOffer(alice_, SeqProxy::rawSequence(env.seq(alice_))).key;
            env(token::createOffer(alice_, nftID, lp(10)), token::Owner(carol_));
            env.close();
            env(token::acceptBuyOffer(carol_, buyIdx), rejected);
            env.close();
            BEAST_EXPECT(expectHolding(env, carol_, gated ? lp(0) : lp(10)));
        }

        // Broker fee: carol_ brokering would receive the fee in LPTokens.
        {
            uint256 const nftID{token::getNextID(env, bob_, 0u, tfTransferable)};
            env(token::mint(bob_, 0), Txflags(tfTransferable));
            env.close();
            uint256 const sellIdx =
                keylet::nftokenOffer(bob_, SeqProxy::rawSequence(env.seq(bob_))).key;
            env(token::createOffer(bob_, nftID, lp(100)), Txflags(tfSellNFToken));
            uint256 const buyIdx =
                keylet::nftokenOffer(alice_, SeqProxy::rawSequence(env.seq(alice_))).key;
            env(token::createOffer(alice_, nftID, lp(110)), token::Owner(bob_));
            env.close();
            env(token::brokerOffers(carol_, buyIdx, sellIdx), token::BrokerFee(lp(5)), rejected);
            env.close();
            BEAST_EXPECT(expectHolding(env, carol_, gated ? lp(0) : lp(15)));
        }

        // Transfer fee: carol_ minted with a fee and would receive it in LPTokens.
        {
            uint256 const nftID{token::getNextID(env, carol_, 0u, tfTransferable, 10'000)};
            env(token::mint(carol_, 0), Txflags(tfTransferable), token::XferFee(10'000));
            env.close();
            // Hand the NFT to bob_ so that carol_ is only the fee recipient.
            uint256 const giftIdx =
                keylet::nftokenOffer(carol_, SeqProxy::rawSequence(env.seq(carol_))).key;
            env(token::createOffer(carol_, nftID, XRP(0)),
                Txflags(tfSellNFToken),
                token::Destination(bob_));
            env.close();
            env(token::acceptSellOffer(bob_, giftIdx));
            env.close();
            uint256 const buyIdx =
                keylet::nftokenOffer(alice_, SeqProxy::rawSequence(env.seq(alice_))).key;
            env(token::createOffer(alice_, nftID, lp(100)), token::Owner(bob_));
            env.close();
            env(token::acceptBuyOffer(bob_, buyIdx), rejected);
            env.close();
            BEAST_EXPECT(expectHolding(env, carol_, gated ? lp(0) : lp(25)));
        }

        // Mint with an Amount creates a sell offer that would pay carol_ in LPTokens.
        env(token::mint(carol_, 0), Txflags(tfTransferable), token::Amount(lp(10)), rejected);
        env.close();
    }

    // An LPToken transfer to an account not authorized for a RequireAuth pool
    // asset, then an AMMClawback by the other issuer onto that unauthorized line.
    void
    testRequireAuthClawbackBypass(FeatureBitset features)
    {
        testcase("RequireAuth LPToken transfer then AMMClawback");

        using namespace jtx;
        Env env{*this, features};

        // Clawback must be enabled before gwc issues.
        Account const gwc{"gwc"};
        Account const gw2{"gw2"};
        auto const usdC = gwc["USD"];
        auto const eur2 = gw2["EUR"];
        env.fund(XRP(30'000), gwc, gw2, alice_, bob_);
        env.close();
        env(fset(gwc, asfAllowTrustLineClawback));
        env(fset(gw2, asfRequireAuth));
        env.close();

        env.trust(usdC(2'000), alice_);
        env.trust(eur2(2'000), alice_);
        env(trust(gw2, eur2(0), alice_, tfSetfAuth));
        env.close();
        env(pay(gwc, alice_, usdC(1'000)));
        env(pay(gw2, alice_, eur2(1'000)));
        env.close();

        AMM amm(env, alice_, usdC(1'000), eur2(1'000));
        auto const lpIssue = amm.lptIssue();

        // bob_ never opens a eur2 line, only an LPToken line.
        env.trust(STAmount{lpIssue, 1'000'000}, bob_);
        env.close();

        if (features[fixCleanup3_5_0])
        {
            // Holding no LPTokens, bob_ has nothing to claw.
            env(pay(alice_, bob_, STAmount{lpIssue, 100}), Ter(tecNO_LINE));
            env.close();
            env(amm::ammClawback(gwc, bob_, usdC, eur2, std::nullopt), Ter(tecAMM_BALANCE));
            env.close();
            BEAST_EXPECT(!env.le(keylet::trustLine(bob_.id(), eur2)));

            // Once gw2 authorizes bob_ the transfer settles, and the
            // clawback returns the paired eur2 to an authorized holder.
            env(trust(gw2, eur2(0), bob_, tfSetfAuth));
            env.close();
            env(pay(alice_, bob_, STAmount{lpIssue, 100}));
            env.close();
            env(amm::ammClawback(gwc, bob_, usdC, eur2, std::nullopt));
            env.close();
            BEAST_EXPECT(env.balance(bob_, eur2) == eur2(100));
        }
        else
        {
            // Pre-amendment bob_ cannot withdraw, yet gwc's clawback lands eur2 on a
            // line gw2 never authorized.
            env(pay(alice_, bob_, STAmount{lpIssue, 100}));
            env.close();
            amm.withdraw(WithdrawArg{.account = bob_, .tokens = 100, .err = Ter(tecNO_LINE)});
            env(amm::ammClawback(gwc, bob_, usdC, eur2, std::nullopt));
            env.close();
            BEAST_EXPECT(env.balance(bob_, eur2) == eur2(100));
        }
    }

    void
    testRequireAuthMPT(FeatureBitset features)
    {
        testcase("RequireAuth MPT pool asset");

        using namespace jtx;

        // An MPT can only be an AMM pool asset once featureMPTokensV2 is
        // enabled.
        if (!features[featureMPTokensV2])
            return;

        Env env{*this, features};
        env.fund(XRP(30'000), gw_, alice_, bob_);
        env.close();

        // gw_ issues an MPT that requires authorization; alice_ is
        // authorized, bob_ is not.
        MPTTester btc(env, gw_, {.holders = {alice_, bob_}, .fund = false});
        btc.create({
            .maxAmt = 1'000'000,
            .authorize = {{alice_}},
            .pay = {{{alice_}, 10'000}},
            .flags = tfMPTRequireAuth | tfMPTCanTrade | tfMPTCanTransfer,
            .authHolder = true,
        });

        AMM const amm(env, alice_, XRP(10'000), btc(10'000));
        auto const lpIssue = amm.lptIssue();

        env.trust(STAmount{lpIssue, 1'000'000}, bob_);
        env.close();

        if (features[fixCleanup3_5_0])
        {
            env(pay(alice_, bob_, STAmount{lpIssue, 100}), Ter(tecNO_AUTH));
            env.close();

            // Authorized for the MPT, bob_ may receive the LPToken.
            btc.authorize({.account = bob_});
            btc.authorize({.account = gw_, .holder = bob_});
        }

        env(pay(alice_, bob_, STAmount{lpIssue, 100}));
        env.close();
        BEAST_EXPECT(expectHolding(env, bob_, STAmount{lpIssue, 100}));
    }

    // A missing pool-asset issuer fails closed. No transaction can delete
    // an issuer that still has trust lines, so the shape is staged on an
    // overlay.
    void
    testRequireAuthMissingIssuer(FeatureBitset features)
    {
        testcase("RequireAuth missing pool asset issuer");

        using namespace jtx;
        Env env{*this, features};
        Account const gw2{"gw2"};
        auto const eur2 = gw2["EUR"];
        AMM const ammAlice = setupRequireAuthPool(env, gw2, eur2);

        // bob_ is authorized for eur2 and holds USD, so only a missing
        // issuer can make the check fail.
        env(trust(gw2, eur2(0), bob_, tfSetfAuth));
        env.trust(eur2(100), bob_);
        env.close();
        BEAST_EXPECT(
            checkLPTokenAuthorization(*env.current(), bob_.id(), ammAlice.lptIssue()) ==
            tesSUCCESS);

        for (Account const& issuer : {gw_, gw2})
        {
            OpenView view(&*env.current());
            auto const sleIssuer = view.read(keylet::account(issuer.id()));
            if (!BEAST_EXPECT(sleIssuer))
                return;
            view.rawErase(std::make_shared<SLE>(*sleIssuer));
            BEAST_EXPECT(
                checkLPTokenAuthorization(view, bob_.id(), ammAlice.lptIssue()) == tecNO_ISSUER);
        }
    }

public:
    void
    run() override
    {
        FeatureBitset const all{jtx::testableAmendments()};

        for (auto const features : {all, all - fixFrozenLPTokenTransfer})
        {
            testDirectStep(features);
            testBookStep(features);
            testOfferCreation(features);
            testOfferCrossing(features);
            testCheck(features);
            testNFTOffers(features);
            testMPTCanTransferDirectStep(features);
            testMPTCanTransferOffer(features);
        }

        for (auto const features : {all, all - fixCleanup3_5_0})
        {
            testRequireAuthPayment(features);
            testRequireAuthDivestPayment(features);
            testRequireAuthOffer(features);
            testRequireAuthSellOffer(features);
            testRequireAuthSellOfferUnauthorized(features);
            testRequireAuthPoolAssetStep(features);
            testRequireAuthLPTokenLPTokenBook(features);
            testRequireAuthLPTokenIOUBook(features);
            testRequireAuthLPTokenMPTBook(features);
            testRequireAuthNFTOffer(features);
            testRequireAuthNFTPayer(features);
            testRequireAuthNFTModes(features);
            testRequireAuthBid(features);
            testRequireAuthClawbackBypass(features);
            testRequireAuthMPT(features);
        }

        testRequireAuthMissingIssuer(all);
    }
};

BEAST_DEFINE_TESTSUITE(LPTokenTransfer, app, xrpl);
}  // namespace xrpl::test
