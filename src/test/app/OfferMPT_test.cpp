#include <test/jtx/AMM.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/PathSet.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/fee.h>
#include <test/jtx/jtx_json.h>
#include <test/jtx/mpt.h>
#include <test/jtx/noop.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>
#include <test/jtx/paths.h>
#include <test/jtx/pay.h>
#include <test/jtx/rate.h>
#include <test/jtx/require.h>
#include <test/jtx/sendmax.h>
#include <test/jtx/tags.h>
#include <test/jtx/ter.h>
#include <test/jtx/ticket.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/helpers/DirectoryHelpers.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Book.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace xrpl::test {

class OfferMPT_test : public beast::unit_test::Suite
{
    static XRPAmount
    reserve(jtx::Env& env, std::uint32_t count)
    {
        return env.current()->fees().accountReserve(count, 1);
    }

    static std::uint32_t
    lastClose(jtx::Env& env)
    {
        return env.current()->header().parentCloseTime.time_since_epoch().count();
    }

public:
    void
    testRmFundedOffer(FeatureBitset features)
    {
        testcase("Incorrect Removal of Funded Offers");

        // We need at least two paths. One at good quality and one at bad
        // quality.  The bad quality path needs two offer books in a row.
        // Each offer book should have two offers at the same quality, the
        // offers should be completely consumed, and the payment should
        // require both offers to be satisfied. The first offer must
        // be "taker gets" XRP. Old, broken would remove the first
        // "taker gets" xrp offer, even though the offer is still funded and
        // not used for the payment.

        using namespace jtx;
        auto const gw = Account{"gateway"};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(10'000), alice, bob, carol, gw);
            env.close();

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = gw, .holders = {alice, bob, carol}});
            auto const btc =
                issue2({.env = env, .token = "BTC", .issuer = gw, .holders = {alice, bob, carol}});

            env(pay(gw, alice, btc(1'000)));

            env(pay(gw, carol, usd(1'000)));
            env(pay(gw, carol, btc(1'000)));

            // Must be two offers at the same quality
            // "taker gets" must be XRP
            // (Different amounts, so I can distinguish the offers)
            env(offer(carol, btc(49), XRP(49)));
            env(offer(carol, btc(51), XRP(51)));

            // Offers for the poor quality path
            // Must be two offers at the same quality
            env(offer(carol, XRP(50), usd(50)));
            env(offer(carol, XRP(50), usd(50)));

            // Offers for the good quality path
            env(offer(carol, btc(1), usd(100)));

            PathSet const paths(TestPath(XRP, usd), TestPath(usd));

            env(pay(alice, bob, usd(100)),
                Json(paths.json()),
                Sendmax(btc(1'000)),
                Txflags(tfPartialPayment));

            env.require(Balance(bob, usd(100)));
            BEAST_EXPECT(
                !isOffer(env, carol, btc(1), usd(100)) && isOffer(env, carol, btc(49), XRP(49)));
        };
        testHelper2TokensMix(test);
    }

    void
    testCanceledOffer(FeatureBitset features)
    {
        testcase("Removing Canceled Offers");

        using namespace jtx;
        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};

        env.fund(XRP(10'000), alice, gw);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

        env(pay(gw, alice, usd(50)));
        env.close();

        auto const offer1Seq = env.seq(alice);

        env(offer(alice, XRP(500), usd(100)), Require(Offers(alice, 1)));
        env.close();

        BEAST_EXPECT(isOffer(env, alice, XRP(500), usd(100)));

        // cancel the offer above and replace it with a new offer
        auto const offer2Seq = env.seq(alice);

        env(offer(alice, XRP(300), usd(100)),
            Json(jss::OfferSequence, offer1Seq),
            Require(Offers(alice, 1)));
        env.close();

        BEAST_EXPECT(
            isOffer(env, alice, XRP(300), usd(100)) && !isOffer(env, alice, XRP(500), usd(100)));

        // Test canceling non-existent offer.
        //      auto const offer3Seq = env.seq (alice);

        env(offer(alice, XRP(400), usd(200)),
            Json(jss::OfferSequence, offer1Seq),
            Require(Offers(alice, 2)));
        env.close();

        BEAST_EXPECT(
            isOffer(env, alice, XRP(300), usd(100)) && isOffer(env, alice, XRP(400), usd(200)));

        // Test cancellation now with OfferCancel tx
        auto const offer4Seq = env.seq(alice);
        env(offer(alice, XRP(222), usd(111)), Require(Offers(alice, 3)));
        env.close();

        BEAST_EXPECT(isOffer(env, alice, XRP(222), usd(111)));
        env(offerCancel(alice, offer4Seq));
        env.close();
        BEAST_EXPECT(env.seq(alice) == offer4Seq + 2);

        BEAST_EXPECT(!isOffer(env, alice, XRP(222), usd(111)));

        // Create an offer that both fails with a tecEXPIRED code and removes
        // an offer.  Show that the attempt to remove the offer fails.
        env.require(Offers(alice, 2));

        env(offer(alice, XRP(5), usd(2)),
            Json(sfExpiration.fieldName, lastClose(env)),
            Json(jss::OfferSequence, offer2Seq),
            Ter(TER{tecEXPIRED}));
        env.close();

        env.require(Offers(alice, 2));
        BEAST_EXPECT(isOffer(env, alice, XRP(300), usd(100)));  // offer2
        BEAST_EXPECT(!isOffer(env, alice, XRP(5), usd(2)));     // expired
    }

    void
    testTinyPayment(FeatureBitset features)
    {
        testcase("Tiny payments");

        // Regression test for tiny payments
        using namespace jtx;
        using namespace std::chrono_literals;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};
        auto const gw = Account{"gw"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(10'000), alice, bob, carol, gw);
            env.close();

            auto const usd = issue1({
                .env = env,
                .token = "USD",
                .issuer = gw,
                .holders = {alice, bob, carol},
                .limit = 400'000'000,
            });
            auto const eur = issue2({
                .env = env,
                .token = "EUR",
                .issuer = gw,
                .holders = {alice, bob, carol},
                .limit = 400'000'000,
            });

            env(pay(gw, alice, usd(100'000'000)));
            env(pay(gw, carol, eur(100'000'000)));

            // Create more offers than the loop max count in DeliverNodeReverse
            // Note: the DeliverNodeReverse code has been removed; however since
            // this is a regression test the original test is being left as-is
            // for now.
            for (int i = 0; i < 101; ++i)
                env(offer(carol, usd(1'000'000), eur(2'000'000)));

            // Original Offer test sends EUR(10**-81). MPT is integral,
            // therefore and integral value is sent respecting the exchange
            // rate. I.e. if EUR(1) is sent then it'll result in USD(0).
            env(pay(alice, bob, eur(2)), Path(~eur), Sendmax(usd(100)));
        };
        testHelper2TokensMix(test);
    }

    void
    testXRPTinyPayment(FeatureBitset features)
    {
        testcase("XRP Tiny payments");

        // Regression test for tiny xrp payments
        // In some cases, when the payment code calculates
        // the amount of xrp needed as input to an xrp->iou offer
        // it would incorrectly round the amount to zero (even when
        // round-up was set to true).
        // The bug would cause funded offers to be incorrectly removed
        // because the code thought they were unfunded.
        // The conditions to trigger the bug are:
        // 1) When we calculate the amount of input xrp needed for an offer
        //    from xrp->iou, the amount is less than 1 drop (after rounding
        //    up the float representation).
        // 2) There is another offer in the same book with a quality
        //    sufficiently bad that when calculating the input amount
        //    needed the amount is not set to zero.

        using namespace jtx;
        using namespace std::chrono_literals;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};
        auto const dan = Account{"dan"};
        auto const erin = Account{"erin"};
        auto const gw = Account{"gw"};

        Env env{*this, features};

        env.fund(XRP(10'000), alice, bob, carol, dan, erin, gw);
        env.close();

        MPT const usd = MPTTester({
            .env = env,
            .issuer = gw,
            .holders = {alice, bob, carol, dan, erin},
            .pay = std::nullopt,
        });
        env(pay(gw, carol, usd(99'999)));
        env(pay(gw, dan, usd(100'000)));
        env(pay(gw, erin, usd(100'000)));
        env.close();

        // Carol doesn't quite have enough funds for this offer
        // The amount left after this offer is taken will cause
        // STAmount to incorrectly round to zero when the next offer
        // (at a good quality) is considered. (when the now removed
        // stAmountCalcSwitchover2 patch was inactive)
        env(offer(carol, drops(1), usd(99'999)));
        // Offer at a quality poor enough so when the input xrp is
        // calculated  in the reverse pass, the amount is not zero.
        env(offer(dan, XRP(100), usd(1)));

        env.close();
        // This is the funded offer that will be incorrectly removed.
        // It is considered after the offer from carol, which leaves a
        // tiny amount left to pay. When calculating the amount of xrp
        // needed for this offer, it will incorrectly compute zero in both
        // the forward and reverse passes (when the now removed
        // stAmountCalcSwitchover2 was inactive.)
        env(offer(erin, drops(2), usd(100'000)));

        env(pay(alice, bob, usd(100'000)),
            Path(~usd),
            Sendmax(XRP(102)),
            Txflags(tfNoRippleDirect | tfPartialPayment));

        env.require(Offers(carol, 0), Offers(dan, 1));

        // offer was correctly consumed. There is still some
        // liquidity left on that offer.
        env.require(Balance(erin, usd(99'999)), Offers(erin, 1));
    }

    void
    testRmSmallIncreasedQOffersXRP(FeatureBitset features)
    {
        testcase("Rm small increased q offers XRP");

        // Carol places an offer, but cannot fully fund the offer. When her
        // funding is taken into account, the offer's quality drops below its
        // initial quality and has an input amount of 1 drop. This is removed as
        // an offer that may block offer books.

        using namespace jtx;
        using namespace std::chrono_literals;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};
        auto const gw = Account{"gw"};

        // Test offer crossing
        for (auto const crossBothOffers : {false, true})
        {
            Env env{*this, features};

            env.fund(XRP(10'000), alice, bob, carol, gw);

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob, carol}});
            // underfund carol's offer
            auto const initialCarolUSD = usd(499);
            env(pay(gw, carol, initialCarolUSD));
            env(pay(gw, bob, usd(100'000)));
            env.close();
            // This offer is underfunded
            env(offer(carol, drops(1), usd(1'000)));
            env.close();
            // offer at a lower quality
            env(offer(bob, drops(2), usd(1'000), tfPassive));
            env.close();
            env.require(Offers(bob, 1), Offers(carol, 1));

            // alice places an offer that crosses carol's; depending on
            // "crossBothOffers" it may cross bob's as well
            auto const aliceTakerGets = crossBothOffers ? drops(2) : drops(1);
            env(offer(alice, usd(1'000), aliceTakerGets));
            env.close();

            env.require(
                Offers(carol, 0),
                Balance(
                    carol,
                    initialCarolUSD));  // offer is removed but not taken
            if (crossBothOffers)
            {
                env.require(
                    Offers(alice, 0), Balance(alice, usd(1'000)));  // alice's offer is crossed
            }
            else
            {
                env.require(
                    Offers(alice, 1), Balance(alice, usd(0)));  // alice's offer is not crossed
            }
        }

        // Test payments
        for (auto const partialPayment : {false, true})
        {
            Env env{*this, features};

            env.fund(XRP(10'000), alice, bob, carol, gw);
            env.close();

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob, carol}});
            auto const initialCarolUSD = usd(999);
            env(pay(gw, carol, initialCarolUSD));
            env.close();
            env(pay(gw, bob, usd(100'000)));
            env.close();
            env(offer(carol, drops(1), usd(1'000)));
            env.close();
            env(offer(bob, drops(2), usd(2'000), tfPassive));
            env.close();
            env.require(Offers(bob, 1), Offers(carol, 1));

            std::uint32_t const flags =
                partialPayment ? (tfNoRippleDirect | tfPartialPayment) : tfNoRippleDirect;

            TER const expectedTer = partialPayment ? TER{tesSUCCESS} : TER{tecPATH_PARTIAL};

            env(pay(alice, bob, usd(5'000)),
                Path(~usd),
                Sendmax(XRP(1)),
                Txflags(flags),
                Ter(expectedTer));
            env.close();

            if (expectedTer == tesSUCCESS)
            {
                env.require(Offers(carol, 0));
                env.require(Balance(carol,
                                    initialCarolUSD));  // offer is removed but not taken
            }
            else
            {
                // TODO: Offers are not removed when payments fail
                // If that is addressed, the test should show that carol's
                // offer is removed but not taken, as in the other branch of
                // this if statement
            }
        }
    }

    void
    testRmSmallIncreasedQOffersMPT(FeatureBitset features)
    {
        testcase("Rm small increased q offers MPT");

        // Carol places an offer, but cannot fully fund the offer. When her
        // funding is taken into account, the offer's quality drops below its
        // initial quality and has an input amount of 1 drop. This is removed as
        // an offer that may block offer books.

        using namespace jtx;
        using namespace std::chrono_literals;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};
        auto const gw = Account{"gw"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            auto const tinyAmount = [&]<typename T>(T const& token) -> PrettyAmount {
                if constexpr (std::is_same_v<T, IOU>)
                {
                    STAmount const amt(
                        token,
                        /*mantissa*/ 1,
                        /*exponent*/ -81);
                    return PrettyAmount(amt, token.account.name());
                }
                else
                {
                    STAmount const amt(
                        token,
                        /*mantissa*/ 1,
                        /*exponent*/ 0);
                    return PrettyAmount(amt, "MPT");
                }
            };

            // Test offer crossing
            for (auto const crossBothOffers : {false, true})
            {
                Env env{*this, features};

                env.fund(XRP(10'000), alice, bob, carol, gw);
                env.close();

                auto const usd = issue1({
                    .env = env,
                    .token = "USD",
                    .issuer = gw,
                    .holders = {alice, bob, carol},
                    .limit = 100'000'000,
                });
                auto const eur = issue2({
                    .env = env,
                    .token = "EUR",
                    .issuer = gw,
                    .holders = {alice, bob, carol},
                    .limit = 100'000'000,
                });
                // underfund carol's offer
                auto const initialCarolUSD = tinyAmount(usd);
                env(pay(gw, carol, initialCarolUSD));
                env(pay(gw, bob, usd(100'000)));
                env(pay(gw, alice, eur(100'000)));
                env.close();
                // This offer is underfunded
                env(offer(carol, eur(10), usd(10'000)));
                env.close();
                // offer at a lower quality
                env(offer(bob, eur(10), usd(5'000), tfPassive));
                env.close();
                env.require(Offers(bob, 1), Offers(carol, 1));

                // alice places an offer that crosses carol's; depending on
                // "crossBothOffers" it may cross bob's as well
                // Whatever
                auto const aliceTakerGets = crossBothOffers ? eur(2) : eur(1);
                env(offer(alice, usd(1'000), aliceTakerGets));
                env.close();

                // carol's offer can be partially crossed when EUR is IOU:
                // 10e-3EUR/1USD
                using TEur = std::decay_t<decltype(eur)>;
                static constexpr bool kIsEuriou = std::is_same_v<TEur, IOU>;
                // partially crossed if IOU, removed but not taken if MPT
                auto const balanceCarolUSD = kIsEuriou ? usd(0) : initialCarolUSD;

                env.require(Offers(carol, 0), Balance(carol, balanceCarolUSD));
                if (crossBothOffers)
                {
                    env.require(
                        Offers(alice, 0), Balance(alice, usd(1'000)));  // alice's offer is crossed
                }
                else
                {
                    // partially crossed if IOU, not crossed if MPT
                    auto const balanceAliceUSD = kIsEuriou ? usd(1) : usd(0);
                    env.require(Offers(alice, 1), Balance(alice, balanceAliceUSD));
                }
            }

            // Test payments
            for (auto const partialPayment : {false, true})
            {
                Env env{*this, features};

                env.fund(XRP(10'000), alice, bob, carol, gw);
                env.close();

                auto const usd = issue1({
                    .env = env,
                    .token = "USD",
                    .issuer = gw,
                    .holders = {alice, bob, carol},
                    .limit = 100'000'000,
                });
                auto const eur = issue2({
                    .env = env,
                    .token = "EUR",
                    .issuer = gw,
                    .holders = {alice, bob, carol},
                    .limit = 100'000'000,
                });
                // underfund carol's offer
                auto const initialCarolUSD = tinyAmount(usd);
                env(pay(gw, carol, initialCarolUSD));
                env(pay(gw, bob, usd(100'000)));
                env(pay(gw, alice, eur(100'000)));
                env.close();
                // This offer is underfunded
                env(offer(carol, eur(10), usd(2'000)));
                env.close();
                env(offer(bob, eur(20), usd(4'000), tfPassive));
                env.close();
                env.require(Offers(bob, 1), Offers(carol, 1));

                std::uint32_t const flags =
                    partialPayment ? (tfNoRippleDirect | tfPartialPayment) : tfNoRippleDirect;

                TER const expectedTer = partialPayment ? TER{tesSUCCESS} : TER{tecPATH_PARTIAL};

                env(pay(alice, bob, usd(5'000)),
                    Path(~usd),
                    Sendmax(eur(100)),
                    Txflags(flags),
                    Ter(expectedTer));
                env.close();

                if (expectedTer == tesSUCCESS)
                {
                    // carol's offer can be partially crossed when EUR is IOU:
                    // 10e-3EUR/1USD
                    using TEur = std::decay_t<decltype(eur)>;
                    static constexpr bool kIsEuriou = std::is_same_v<TEur, IOU>;
                    // partially crossed if IOU, removed but not taken if MPT
                    auto const balanceCarolUSD = kIsEuriou ? usd(0) : initialCarolUSD;
                    env.require(Offers(carol, 0));
                    env.require(Balance(carol, balanceCarolUSD));
                }
                else
                {
                    // TODO: Offers are not removed when payments fail
                    // If that is addressed, the test should show that carol's
                    // offer is removed but not taken, as in the other branch of
                    // this if statement
                }
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testMPTIssuerOfferUsesRemainingCapacity(FeatureBitset features)
    {
        testcase("MPT issuer offer dust removal uses remaining issuance capacity");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const carol{"carol"};
        Account const bob{"bob"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, carol, bob);
        env.close();

        MPTTester const musd(
            {.env = env, .issuer = issuer, .holders = {carol, bob}, .maxAmt = 101});

        // The issuer offer is fully fundable when placed. Later issuance leaves
        // only one MPT of remaining capacity, so this issuer-owned MPT offer
        // must be clipped by owner funds just like a holder-funded offer.
        auto const issuerOfferSeq = env.seq(issuer);
        env(offer(issuer, drops(1), musd(100)));
        env.close();

        env(pay(issuer, carol, musd(100)));
        env.close();
        BEAST_EXPECT(env.balance(issuer, musd) == musd(-100));
        BEAST_EXPECT(env.balance(carol, musd) == musd(100));

        // Carol's same-quality offer provides the legitimately funded side of
        // the crossing. Without the issuer-cap dust-removal check, Bob would
        // receive Carol's 100 MPT plus one free self-issued MPT from issuer's
        // stale offer while paying only Carol's one drop.
        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, drops(1), musd(100)));
        env.close();

        auto const issuerOffer = keylet::offer(issuer.id(), SeqProxy::rawSequence(issuerOfferSeq));
        auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
        BEAST_EXPECT(env.le(issuerOffer) != nullptr);
        BEAST_EXPECT(env.le(carolOffer) != nullptr);

        env(offer(bob, musd(101), drops(2), tfImmediateOrCancel));
        env.close();

        BEAST_EXPECT(env.le(issuerOffer) == nullptr);
        BEAST_EXPECT(env.le(carolOffer) == nullptr);
        env.require(Offers(issuer, 0), Offers(carol, 0), Offers(bob, 0));
        BEAST_EXPECT(env.balance(issuer, musd) == musd(-100));
        BEAST_EXPECT(env.balance(carol, musd) == musd(0));
        BEAST_EXPECT(env.balance(bob, musd) == musd(100));
    }

    // Issuer-owned MPT sell offer + transfer fee + remaining capacity 1.
    //
    // OfferStream's dust check is fee-blind: it clips by owner funds only, sees
    // 1 MPT for 1 XRP and keeps the offer. BookStep then ceils ownerGives for
    // the fee and floors funds/rate back to 0, so the offer can't give anyone a
    // single unit. It used to be consumed as a zero slice and left at the tip
    // of the book; under featureMPTokensV2 it is removed instead. The removal
    // survives the taker's tecKILLED because CreateOffer applies sbCancel when
    // applyGuts fails.
    void
    testMPTOfferFeeZeroOutRemoved(FeatureBitset features)
    {
        testcase("MPT offer whose funded output rounds to zero is removed");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const bob{"bob"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, bob);
        env.close();

        // 10% transfer fee: Rate = QUALITY_ONE + 10_000 * 10_000 = 1.1e9.
        // floor(1 * QUALITY_ONE / rate) == 0, which is the BookStep clip.
        constexpr std::uint16_t kTenPercentFee = 10'000;
        MPTTester const usd({
            .env = env,
            .issuer = issuer,
            .holders = {bob},
            .transferFee = kTenPercentFee,
            .maxAmt = 1,
        });
        BEAST_EXPECT(usd.checkTransferFee(kTenPercentFee));

        // TakerPays is large enough that quality-scaling 100 MPT → 1 MPT still
        // leaves TakerPays >= 1 drop, so OfferStream keeps the offer. The
        // 1-drop offer in testMPTIssuerOfferUsesRemainingCapacity is dust
        // removed there instead (its scaled TakerPays rounds to 0).
        auto const issuerOfferSeq = env.seq(issuer);
        env(offer(issuer, XRP(100), usd(100)));
        env.close();

        auto const issuerOffer = keylet::offer(issuer.id(), SeqProxy::rawSequence(issuerOfferSeq));
        BEAST_EXPECT(env.le(issuerOffer) != nullptr);
        BEAST_EXPECT(env.balance(issuer, usd) == usd(0));

        auto const bobXRPBefore = env.balance(bob);
        auto const bobMPTBefore = env.balance(bob, usd);
        auto const fee = env.current()->fees().base;

        // Offer crossing sets ownerPaysTransferFee=true, so trOut is the 10%
        // rate (Payment would use QUALITY_ONE and would not hit this).
        env(offer(bob, usd(100), XRP(100), tfImmediateOrCancel), Ter(tecKILLED));
        env.close();

        // The unfillable offer is gone, nothing was issued, and Bob's IOC does
        // not rest.
        BEAST_EXPECT(env.le(issuerOffer) == nullptr);
        BEAST_EXPECT(env.balance(issuer, usd) == usd(0));
        BEAST_EXPECT(env.balance(bob, usd) == bobMPTBefore);
        BEAST_EXPECT(env.balance(bob) == bobXRPBefore - fee);
        env.require(Offers(issuer, 0), Offers(bob, 0));
    }

    // Same zero-output offer, but with funded liquidity behind it.
    //
    // A consumed zero slice makes the step produce nothing, so the strand is
    // found dry in rev (StrandFlow) and dropped, and Carol's offer is never
    // reached — the tip offer blocks the book for every taker, permanently.
    // Removing it lets the same transaction cross Carol.
    void
    testMPTOfferFeeZeroOutUnblocksBook(FeatureBitset features)
    {
        testcase("MPT zero-output offer does not block the book");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const carol{"carol"};
        Account const bob{"bob"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, carol, bob);
        env.close();

        constexpr std::uint16_t kTenPercentFee = 10'000;
        MPT const usd = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {carol, bob},
            .transferFee = kTenPercentFee,
            .maxAmt = 101,
        });

        // Leaves the issuer one MPT of issuance capacity, which the 10% fee
        // rounds down to zero output.
        env(pay(issuer, carol, usd(100)));
        env.close();

        // The issuer's offer is the better quality, so it sits at the tip.
        auto const issuerOfferSeq = env.seq(issuer);
        env(offer(issuer, XRP(100), usd(100)));
        env.close();

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, XRP(200), usd(100)));
        env.close();

        auto const issuerOffer = keylet::offer(issuer.id(), SeqProxy::rawSequence(issuerOfferSeq));
        auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
        BEAST_EXPECT(env.le(issuerOffer) != nullptr);
        BEAST_EXPECT(env.le(carolOffer) != nullptr);

        env(offer(bob, usd(50), XRP(100)));
        env.close();

        // The issuer's offer is removed and Bob crosses Carol in the same
        // transaction. Carol pays the 10% fee on top of the 50 she gives.
        BEAST_EXPECT(env.le(issuerOffer) == nullptr);
        BEAST_EXPECT(env.balance(bob, usd) == usd(50));
        BEAST_EXPECT(env.balance(carol, usd) == usd(45));
        BEAST_EXPECT(env.balance(issuer, usd) == usd(-95));

        auto const sle = env.le(carolOffer);
        BEAST_EXPECT(sle != nullptr);
        if (sle)
        {
            BEAST_EXPECT((*sle)[sfTakerPays] == XRP(100));
            BEAST_EXPECT((*sle)[sfTakerGets] == usd(50));
        }
        env.require(Offers(issuer, 0), Offers(carol, 1), Offers(bob, 0));
    }

    // Same tip-block as testMPTOfferFeeZeroOutUnblocksBook, but the unfillable
    // offer is a holder's. isFunded() is IOU-issuer only, so 1 MPT + a 10% fee
    // floors the same way. Not specific to issuerSelfDebitHookMPT.
    void
    testMPTHolderOfferFeeZeroOutUnblocksBook(FeatureBitset features)
    {
        testcase("MPT holder zero-output offer does not block the book");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const alice{"alice"};
        Account const carol{"carol"};
        Account const bob{"bob"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, alice, carol, bob);
        env.close();

        constexpr std::uint16_t kTenPercentFee = 10'000;
        MPT const usd = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {alice, carol, bob},
            .transferFee = kTenPercentFee,
        });

        env(pay(issuer, alice, usd(1)));
        env(pay(issuer, carol, usd(100)));
        env.close();

        auto const aliceOfferSeq = env.seq(alice);
        env(offer(alice, XRP(100), usd(100)));
        env.close();

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, XRP(200), usd(100)));
        env.close();

        auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
        auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
        BEAST_EXPECT(env.le(aliceOffer) != nullptr);
        BEAST_EXPECT(env.le(carolOffer) != nullptr);

        env(offer(bob, usd(50), XRP(100)));
        env.close();

        BEAST_EXPECT(env.le(aliceOffer) == nullptr);
        BEAST_EXPECT(env.balance(alice, usd) == usd(1));
        BEAST_EXPECT(env.balance(bob, usd) == usd(50));
        BEAST_EXPECT(env.balance(carol, usd) == usd(45));

        auto const sle = env.le(carolOffer);
        BEAST_EXPECT(sle != nullptr);
        if (sle)
        {
            BEAST_EXPECT((*sle)[sfTakerPays] == XRP(100));
            BEAST_EXPECT((*sle)[sfTakerGets] == usd(50));
        }
        env.require(Offers(alice, 0), Offers(carol, 1), Offers(bob, 0));
    }

    // The MaximumAmount limit on an MPT input can also clip an offer's output
    // to zero. That slice is consumed rather than removed: the rest of the
    // offer is still funded, so it must stay on the book. The owner here is
    // the output issuer, so consumeOffer() reaches issuerSelfDebitHookMPT()
    // with a zero amount, which the hook has to tolerate (it used to assert
    // amount > 0 and abort a Debug build).
    void
    testMPTIssuerOfferZeroSelfDebit(FeatureBitset features)
    {
        testcase("MPT issuer offer clipped to zero output by the issuance cap");

        using namespace jtx;

        Account const issuerA{"issuerA"};
        Account const issuerB{"issuerB"};
        Account const alice{"alice"};
        Account const bob{"bob"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuerA, issuerB, alice, bob);
        env.close();

        // BookStep limits an MPT input to MaximumAmount (see maxIn_). a's cap
        // is far below the offer's TakerPays, so limitStepIn() scales TakerGets
        // down to floor(10 * 1 / 1'000) == 0.
        MPT const a =
            MPTTester({.env = env, .issuer = issuerA, .holders = {alice, issuerB}, .maxAmt = 10});
        MPT const b = MPTTester({.env = env, .issuer = issuerB, .holders = {bob}});

        env(pay(issuerA, alice, a(10)));
        env.close();

        auto const offerSeq = env.seq(issuerB);
        env(offer(issuerB, a(1'000), b(1)));
        env.close();

        auto const bookOffer = keylet::offer(issuerB.id(), SeqProxy::rawSequence(offerSeq));
        BEAST_EXPECT(env.le(bookOffer) != nullptr);

        env(pay(alice, bob, b(1)),
            Sendmax(a(10)),
            Path(~b),
            Txflags(tfNoRippleDirect),
            Ter(tecPATH_PARTIAL));
        env.close();

        // The step produces nothing, so the payment can't deliver, and the
        // capped offer is left on the book untouched.
        BEAST_EXPECT(env.le(bookOffer) != nullptr);
        BEAST_EXPECT(env.balance(alice, a) == a(10));
        BEAST_EXPECT(env.balance(issuerB, a) == a(0));
        BEAST_EXPECT(env.balance(bob, b) == b(0));
    }

    // IOU twin, pre and post featureMPTokensV2.
    //
    // An IOU issuer is isFunded() (unlimited), so they never take the
    // funds < ownerGives clip. A holder does. Alice's TakerGets is the smallest
    // IOU (1e-81) and floor(funds * QUALITY_ONE / 1.1e9) == 0, because the
    // mantissa can no longer renormalize at the minimum exponent. The offer
    // survives OfferStream's dust check through its TakerPays >= TakerGets
    // early return, so this is the IOU shape that can block a book: quality
    // <= 1 with an epsilon-funded owner.
    //
    // Pre-amendment BookStep consumes a zero slice, Alice's offer stays at the
    // tip and Carol's funded offer is unreachable. Post-amendment Alice's offer
    // is removed and the same transaction crosses Carol.
    void
    testIOUOfferFeeZeroOutSlice(FeatureBitset features)
    {
        testcase("IOU offer whose funded output rounds to zero");

        using namespace jtx;

        // EUR has no transfer rate, so the taker is not grossed up on the
        // input and the crossed amounts stay round.
        auto const test = [&](FeatureBitset const& fs) {
            Account const gw{"gateway"};
            Account const gw2{"gateway2"};
            Account const alice{"alice"};
            Account const carol{"carol"};
            Account const dan{"dan"};
            auto const usd = gw["USD"];
            auto const eur = gw2["EUR"];

            Env env{*this, fs};
            env.fund(XRP(10'000), gw, gw2, alice, carol, dan);
            env.close();

            env(rate(gw, 1.1));
            env.trust(usd(10'000), alice, carol, dan);
            env.trust(eur(10'000), alice, carol, dan);
            env.close();

            env(pay(gw, alice, usd(kEpsilon)));
            env(pay(gw, carol, usd(100)));
            env(pay(gw2, dan, eur(1'000)));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(kEpsilon));

            // Alice is at the tip (1 USD per EUR), Carol behind her (0.5).
            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, eur(100), usd(100)));
            env.close();

            auto const carolOfferSeq = env.seq(carol);
            env(offer(carol, eur(200), usd(100)));
            env.close();

            auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
            auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
            BEAST_EXPECT(env.le(aliceOffer) != nullptr);
            BEAST_EXPECT(env.le(carolOffer) != nullptr);

            env(offer(dan, usd(50), eur(100)));
            env.close();

            if (fs[featureMPTokensV2])
            {
                // Alice's offer is removed, Dan crosses Carol.
                BEAST_EXPECT(env.le(aliceOffer) == nullptr);
                BEAST_EXPECT(env.balance(dan, usd) == usd(50));
                BEAST_EXPECT(env.balance(dan, eur) == eur(900));
                BEAST_EXPECT(env.balance(carol, usd) == usd(45));
                BEAST_EXPECT(env.balance(carol, eur) == eur(100));

                auto const sle = env.le(carolOffer);
                BEAST_EXPECT(sle != nullptr);
                if (sle)
                {
                    BEAST_EXPECT((*sle)[sfTakerPays] == eur(100));
                    BEAST_EXPECT((*sle)[sfTakerGets] == usd(50));
                }
                env.require(Offers(alice, 0), Offers(carol, 1), Offers(dan, 0));
            }
            else
            {
                // Alice's offer is consumed as a zero slice: the SLE is
                // unchanged, Carol is never reached and Dan's offer rests.
                auto const sle = env.le(aliceOffer);
                BEAST_EXPECT(sle != nullptr);
                if (sle)
                {
                    BEAST_EXPECT((*sle)[sfTakerPays] == eur(100));
                    BEAST_EXPECT((*sle)[sfTakerGets] == usd(100));
                }
                BEAST_EXPECT(env.balance(dan, usd) == usd(0));
                BEAST_EXPECT(env.balance(dan, eur) == eur(1'000));
                BEAST_EXPECT(env.balance(carol, usd) == usd(100));
                BEAST_EXPECT(env.le(carolOffer) != nullptr);
                env.require(Offers(alice, 1), Offers(carol, 1), Offers(dan, 1));
            }

            // Alice keeps her epsilon either way.
            BEAST_EXPECT(env.balance(alice, usd) == usd(kEpsilon));
        };

        test(features - featureMPTokensV2);
        test(features);
    }

    // OfferStream keeps an offer when ownerFunds >= TakerGets. BookStep then
    // clips against TakerGets * transferRate. For TakerPays of 1 integral
    // unit and funds in [TakerGets, TakerGets*rate), that clip truncates
    // TakerPays to 0 while leaving a positive out. Without the BookStep
    // guard the issuer of the input MPT (BookStep is strand[0]) would take
    // the funded TakerGets for free. Offer crossing, not Payment: only
    // crossing sets ownerPaysTransferFee, so trOut is the fee rate.
    void
    testMPTOfferFeeZeroInRemoved(FeatureBitset features)
    {
        testcase(
            "MPT offer whose fee-clipped input truncates to zero is "
            "removed");

        using namespace jtx;

        // 10%: ownerGives = 1000 * 1.1 = 1100. funds = 1001 is in
        // [1000, 1100). floor(1001 / 1.1) = 910 out; in = floor(910/1000)
        // = 0.
        constexpr std::uint16_t kTenPercentFee = 10'000;

        auto const run = [&](auto&& makeOut) {
            Account const bondIssuer{"bondIssuer"};
            Account const outIssuer{"outIssuer"};
            Account const alice{"alice"};

            Env env{*this, features};
            env.fund(XRP(10'000), bondIssuer, outIssuer, alice);
            env.close();

            MPT const bond = MPTTester({.env = env, .issuer = bondIssuer, .holders = {alice}});
            auto const out = makeOut(env, outIssuer, bondIssuer, alice, kTenPercentFee);

            env(pay(outIssuer, alice, out(1'001)));
            env.close();

            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, bond(1), out(1'000)));
            env.close();

            auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
            BEAST_EXPECT(env.le(aliceOffer) != nullptr);
            BEAST_EXPECT(env.balance(alice, out) == out(1'001));

            auto const issuerOutBefore = env.balance(bondIssuer, out);

            // bondIssuer is the input-MPT issuer, so BookStep is first
            // and a zero-in / positive-out strand would have been applied.
            env(offer(bondIssuer, out(1'000), bond(1), tfImmediateOrCancel), Ter(tecKILLED));
            env.close();

            BEAST_EXPECT(env.le(aliceOffer) == nullptr);
            BEAST_EXPECT(env.balance(alice, out) == out(1'001));
            BEAST_EXPECT(env.balance(alice, bond) == bond(0));
            BEAST_EXPECT(env.balance(bondIssuer, out) == issuerOutBefore);
            env.require(Offers(alice, 0), Offers(bondIssuer, 0));
        };

        run([&](Env& env,
                Account const& gw,
                Account const& taker,
                Account const& alice,
                std::uint16_t) {
            auto const usd = gw["USD"];
            env(rate(gw, 1.1));
            env.trust(usd(10'000), alice, taker);
            env.close();
            return usd;
        });

        run([&](Env& env,
                Account const& gw,
                Account const& taker,
                Account const& alice,
                std::uint16_t fee) {
            return MPT(MPTTester(
                {.env = env, .issuer = gw, .holders = {alice, taker}, .transferFee = fee}));
        });
    }

    // Same un-fillable tip, with funded liquidity behind it. Removing the
    // zero-in offer lets the same crossing reach Carol. A consumed zero-in
    // slice would have succeeded as a strand (out > 0) and never tried her.
    void
    testMPTOfferFeeZeroInUnblocksBook(FeatureBitset features)
    {
        testcase("MPT zero-input offer does not block the book");

        using namespace jtx;

        Account const bondIssuer{"bondIssuer"};
        Account const gw{"gateway"};
        Account const alice{"alice"};
        Account const carol{"carol"};
        auto const usd = gw["USD"];

        Env env{*this, features};
        env.fund(XRP(10'000), bondIssuer, gw, alice, carol);
        env.close();

        MPT const bond = MPTTester({.env = env, .issuer = bondIssuer, .holders = {alice, carol}});

        env(rate(gw, 1.1));
        env.trust(usd(10'000), alice, carol, bondIssuer);
        env.close();

        env(pay(gw, alice, usd(1'001)));
        env(pay(gw, carol, usd(2'000)));
        env.close();

        // Alice is the better quality (1000 USD / 1 BOND) and sits at the
        // tip. Her 1001 USD cannot cover the 10% fee on 1000.
        auto const aliceOfferSeq = env.seq(alice);
        env(offer(alice, bond(1), usd(1'000)));
        env.close();

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, bond(2), usd(1'000)));
        env.close();

        auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
        auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
        BEAST_EXPECT(env.le(aliceOffer) != nullptr);
        BEAST_EXPECT(env.le(carolOffer) != nullptr);

        env(offer(bondIssuer, usd(500), bond(1)));
        env.close();

        // Alice's offer is removed unconsumed. BondIssuer crosses Carol
        // for 500 USD; Carol pays the 10% fee on that 500.
        BEAST_EXPECT(env.le(aliceOffer) == nullptr);
        BEAST_EXPECT(env.balance(alice, usd) == usd(1'001));
        BEAST_EXPECT(env.balance(alice, bond) == bond(0));
        BEAST_EXPECT(env.balance(bondIssuer, usd) == usd(500));
        BEAST_EXPECT(env.balance(carol, usd) == usd(1'450));
        BEAST_EXPECT(env.balance(carol, bond) == bond(1));

        auto const sle = env.le(carolOffer);
        BEAST_EXPECT(sle != nullptr);
        if (sle)
        {
            BEAST_EXPECT((*sle)[sfTakerPays] == bond(1));
            BEAST_EXPECT((*sle)[sfTakerGets] == usd(500));
        }
        env.require(Offers(alice, 0), Offers(carol, 1), Offers(bondIssuer, 0));
    }

    // TakerPays = 2 in the same funds window must still fill: the clip
    // leaves in = 1, not 0. A too-broad "any reduced offer" guard would
    // wrongly delete it.
    void
    testMPTOfferFeePartialInStillFills(FeatureBitset features)
    {
        testcase("MPT offer with TakerPays 2 still fills after the fee clip");

        using namespace jtx;

        Account const bondIssuer{"bondIssuer"};
        Account const gw{"gateway"};
        Account const alice{"alice"};
        auto const usd = gw["USD"];

        Env env{*this, features};
        env.fund(XRP(10'000), bondIssuer, gw, alice);
        env.close();

        MPT const bond = MPTTester({.env = env, .issuer = bondIssuer, .holders = {alice}});

        env(rate(gw, 1.1));
        env.trust(usd(10'000), alice, bondIssuer);
        env.close();

        env(pay(gw, alice, usd(1'001)));
        env.close();

        auto const aliceOfferSeq = env.seq(alice);
        env(offer(alice, bond(2), usd(1'000)));
        env.close();

        auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
        BEAST_EXPECT(env.le(aliceOffer) != nullptr);

        env(offer(bondIssuer, usd(1'000), bond(2), tfImmediateOrCancel));
        env.close();

        // in' = floor(2 * 1001 / 1100) = 1; out = 910. Alice pays her
        // whole 1001 (ownerGives) and is credited 1 BOND. The leftover
        // {1, 90} is unfunded after that debit, so it is deleted.
        BEAST_EXPECT(env.le(aliceOffer) == nullptr);
        BEAST_EXPECT(env.balance(alice, usd) == usd(0));
        BEAST_EXPECT(env.balance(alice, bond) == bond(1));
        BEAST_EXPECT(env.balance(bondIssuer, usd) == usd(910));
        env.require(Offers(alice, 0), Offers(bondIssuer, 0));
    }

    // A funds-limited MPT offer delivers floor(funds / rate), so the owner
    // owes ceil(out × rate), not all of funds. With a 1.5 rate, 10 funds 6 out,
    // which costs 9; 11 funds 7 out, which costs exactly 11.
    void
    testMPTOfferFundsLimitedOwnerPays(FeatureBitset features)
    {
        testcase("Funds-limited MPT offer owner pays ceil(out * rate)");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const seller{"seller"};
        Account const buyer{"buyer"};

        struct TestCase
        {
            std::int64_t funds;
            std::int64_t out;
            std::int64_t paid;
        };
        for (auto const& tc : {
                 TestCase{.funds = 10, .out = 6, .paid = 9},
                 TestCase{.funds = 11, .out = 7, .paid = 11},
             })
        {
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, seller, buyer);
            env.close();

            // TransferFee 50'000 is a 1.5 rate.
            MPT const usd = MPTTester(
                {.env = env, .issuer = issuer, .holders = {seller, buyer}, .transferFee = 50'000});

            env(pay(issuer, seller, usd(tc.funds)));
            env.close();

            env(offer(seller, XRP(100), usd(100)));
            env.close();

            auto const sellerXRPBefore = env.balance(seller);

            env(offer(buyer, usd(100), XRP(100)));
            env.close();

            // Only the fee is burned: OutstandingAmount drops by paid - out.
            BEAST_EXPECT(env.balance(buyer, usd) == usd(tc.out));
            BEAST_EXPECT(env.balance(seller, usd) == usd(tc.funds - tc.paid));
            BEAST_EXPECT(env.balance(seller) == sellerXRPBefore + XRP(tc.out));
            BEAST_EXPECT(env.balance(issuer, usd) == usd(-(tc.funds - tc.paid + tc.out)));
            env.require(Offers(seller, 0), Offers(buyer, 1));
        }
    }

    // After the fix the owner keeps a unit that can't fund any output. The
    // zero-out removal deletes the offer, and the same crossing reaches Carol.
    void
    testMPTOfferFundsLimitedDustUnblocksBook(FeatureBitset features)
    {
        testcase("Funds-limited MPT offer leftover does not block the book");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const seller{"seller"};
        Account const carol{"carol"};
        Account const buyer{"buyer"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, seller, carol, buyer);
        env.close();

        MPT const usd = MPTTester({
            .env = env,
            .issuer = issuer,
            .holders = {seller, carol, buyer},
            .transferFee = 50'000,
        });

        env(pay(issuer, seller, usd(10)));
        env(pay(issuer, carol, usd(100)));
        env.close();

        // The seller's offer is the better quality, so it sits at the tip.
        auto const sellerOfferSeq = env.seq(seller);
        env(offer(seller, XRP(100), usd(100)));
        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, XRP(200), usd(100)));
        env.close();

        env(offer(buyer, usd(10), XRP(20)));
        env.close();

        // The seller gives 6 for 6 XRP and pays 9, keeping 1. That unit funds
        // floor(1 / 1.5) = 0, so the offer is removed. Carol gives the other 4
        // for 8 XRP and pays ceil(4 * 1.5) = 6.
        BEAST_EXPECT(
            env.le(keylet::offer(seller.id(), SeqProxy::rawSequence(sellerOfferSeq))) == nullptr);
        BEAST_EXPECT(env.balance(seller, usd) == usd(1));
        BEAST_EXPECT(env.balance(carol, usd) == usd(94));
        BEAST_EXPECT(env.balance(buyer, usd) == usd(10));
        BEAST_EXPECT(env.balance(issuer, usd) == usd(-105));

        auto const sle = env.le(keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq)));
        BEAST_EXPECT(sle != nullptr);
        if (sle)
        {
            BEAST_EXPECT((*sle)[sfTakerPays] == XRP(192));
            BEAST_EXPECT((*sle)[sfTakerGets] == usd(96));
        }
        env.require(Offers(seller, 0), Offers(carol, 1), Offers(buyer, 0));
    }

    // XRP twin of the zero-in fee clip. TakerPays of 1 drop truncates to 0
    // in the same funds window. XrpEndpointStep precedes BookStep, so the
    // strand dries instead of applying the zero-in slice: pre-amendment the
    // tip stays and Carol is unreachable (a stuck book, not theft).
    // Post-amendment the tip is removed and the same crossing reaches Carol.
    void
    testXRPOfferFeeZeroInSlice(FeatureBitset features)
    {
        testcase("XRP offer whose fee-clipped input truncates to zero");

        using namespace jtx;

        auto const test = [&](FeatureBitset const& fs) {
            Account const gw{"gateway"};
            Account const alice{"alice"};
            Account const carol{"carol"};
            Account const dan{"dan"};
            auto const usd = gw["USD"];

            Env env{*this, fs};
            env.fund(XRP(10'000), gw, alice, carol, dan);
            env.close();

            env(rate(gw, 1.1));
            env.trust(usd(10'000), alice, carol, dan);
            env.close();

            env(pay(gw, alice, usd(1'001)));
            env(pay(gw, carol, usd(2'000)));
            env.close();

            // Alice at the tip (1000 USD per drop), Carol behind (500).
            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, drops(1), usd(1'000)));
            env.close();

            auto const carolOfferSeq = env.seq(carol);
            env(offer(carol, drops(2), usd(1'000)));
            env.close();

            auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
            auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
            BEAST_EXPECT(env.le(aliceOffer) != nullptr);
            BEAST_EXPECT(env.le(carolOffer) != nullptr);

            env(offer(dan, usd(500), drops(1)));
            env.close();

            if (fs[featureMPTokensV2])
            {
                // Alice's offer is removed, Dan crosses Carol.
                BEAST_EXPECT(env.le(aliceOffer) == nullptr);
                BEAST_EXPECT(env.balance(dan, usd) == usd(500));
                BEAST_EXPECT(env.balance(carol, usd) == usd(1'450));

                auto const sle = env.le(carolOffer);
                BEAST_EXPECT(sle != nullptr);
                if (sle)
                {
                    BEAST_EXPECT((*sle)[sfTakerPays] == drops(1));
                    BEAST_EXPECT((*sle)[sfTakerGets] == usd(500));
                }
                env.require(Offers(alice, 0), Offers(carol, 1), Offers(dan, 0));
            }
            else
            {
                // The strand dries on Alice's zero-in slice: her SLE is
                // unchanged, Carol is never reached and Dan's offer rests.
                auto const sle = env.le(aliceOffer);
                BEAST_EXPECT(sle != nullptr);
                if (sle)
                {
                    BEAST_EXPECT((*sle)[sfTakerPays] == drops(1));
                    BEAST_EXPECT((*sle)[sfTakerGets] == usd(1'000));
                }
                BEAST_EXPECT(env.balance(dan, usd) == usd(0));
                BEAST_EXPECT(env.balance(carol, usd) == usd(2'000));
                env.require(Offers(alice, 1), Offers(carol, 1), Offers(dan, 1));
            }

            // Alice keeps her USD either way.
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'001));
        };

        test(features - featureMPTokensV2);
        test(features);
    }

    // An MPT TakerPays whose legacy divide() quotient lands in [2^63, 2^64)
    // used to be read as a negative rate, and getRate() dropped the sign, so
    // the offer was indexed at a far better quality than its amounts. It must
    // rest at its true quality, behind a normally priced offer.
    void
    testMPTOfferLargeTakerPaysQuality(FeatureBitset features)
    {
        testcase("MPT offer with a large TakerPays rests at its true quality");

        using namespace jtx;

        Account const gw{"gateway"};
        Account const alice{"alice"};
        Account const carol{"carol"};
        auto const usd = gw["USD"];

        Env env{*this, features};
        env.fund(XRP(10'000), gw, alice, carol);
        env.close();

        MPT const mpt = MPTTester({.env = env, .issuer = gw, .holders = {alice, carol}});

        env.trust(usd(10'000), alice, carol);
        env.close();

        STAmount const dust{usd.issue(), 1, -7};
        env(pay(gw, alice, dust));
        env(pay(gw, carol, usd(100)));
        env.close();

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, mpt(100), usd(100)));
        env.close();

        STAmount const largeMpt = mpt(184'467'440'737'095'516);
        auto const aliceOfferSeq = env.seq(alice);
        env(offer(alice, largeMpt, dust));
        env.close();

        auto const dirQuality = [&](Account const& owner, std::uint32_t seq) {
            auto const sle = env.le(keylet::offer(owner.id(), SeqProxy::rawSequence(seq)));
            BEAST_EXPECT(sle != nullptr);
            if (!sle)
                return STAmount{};
            return amountFromQuality(getQuality(sle->getFieldH256(sfBookDirectory)));
        };

        auto const aliceRate = dirQuality(alice, aliceOfferSeq);
        auto const carolRate = dirQuality(carol, carolOfferSeq);
        BEAST_EXPECT(aliceRate == STAmount(noIssue(), Number{largeMpt} / Number{dust}));
        BEAST_EXPECT(carolRate == STAmount(noIssue(), 1));
        // A higher rate is a worse quality: Carol's offer is the tip.
        BEAST_EXPECT(carolRate < aliceRate);
    }

    void
    testPartiallyFundedMPTInputOfferZeroInput(FeatureBitset features)
    {
        using namespace jtx;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        {
            testcase("Partially funded MPT/XRP input offer cannot be consumed for free");

            Env env{*this, features};
            auto const gw = Account{"gw"};

            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPTTester const usd({.env = env, .issuer = gw, .holders = {alice}});

            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, usd(1), drops(1'000'000)));
            env.close();

            auto const targetBalance = reserve(env, 2) + drops(999'999);
            auto const drain = env.balance(alice).value().xrp() - targetBalance.value().xrp() -
                env.current()->fees().base;
            env(pay(alice, gw, drops(drain)));
            env.close();

            auto const aliceXRPBefore = env.balance(alice);
            auto const bobXRPBefore = env.balance(bob);

            env(pay(gw, bob, drops(1'000'000)),
                Sendmax(usd(1)),
                Path(~XRP),
                Txflags(tfNoRippleDirect | tfPartialPayment),
                Ter(tecPATH_DRY));
            env.close();

            // alice's offer sells 1,000,000 drops for usd(1) but she can fund
            // only 999,999. Filling the clipped remainder would require a
            // fractional usd (MPT) input that rounds down to zero, so without
            // the fix the taker could take the funded drops for free.
            // shouldRmSmallIncreasedQOffer() now treats the MPT input as
            // integral (like XRP) and removes the degraded offer, so the
            // payment goes dry. The removal happens only inside the crossing:
            // tecPATH_DRY discards everything but the fee, so the offer itself
            // stays in the ledger, unconsumed.
            BEAST_EXPECT(
                env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq))) != nullptr);
            BEAST_EXPECT(env.balance(alice) == aliceXRPBefore);
            BEAST_EXPECT(env.balance(bob) == bobXRPBefore);
        }

        {
            testcase("Partially funded MPT/IOU input offer cannot be consumed for free");

            Env env{*this, features};
            auto const mptIssuer = Account{"mptIssuer"};
            auto const iouIssuer = Account{"iouIssuer"};

            env.fund(XRP(10'000), mptIssuer, iouIssuer, alice, bob);
            env.close();

            auto const eur = iouIssuer["EUR"];
            env.trust(eur(100), alice, bob);
            env(pay(iouIssuer, alice, eur(0.5)));
            env.close();

            MPTTester const usd({.env = env, .issuer = mptIssuer, .holders = {alice}});

            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, usd(1), eur(1)));
            env.close();

            auto const aliceEURBefore = env.balance(alice, eur);
            auto const bobEURBefore = env.balance(bob, eur);

            env(pay(mptIssuer, bob, eur(1)),
                Sendmax(usd(1)),
                Path(~eur),
                Txflags(tfNoRippleDirect | tfPartialPayment),
                Ter(tecPATH_DRY));
            env.close();

            // Same zero-input regression as the MPT/XRP case above, but with
            // an IOU (eur) output leg: the fractional usd (MPT) input rounds
            // to zero. The degraded offer is removed during crossing, the
            // payment goes dry, and tecPATH_DRY leaves the offer in the ledger.
            BEAST_EXPECT(
                env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq))) != nullptr);
            BEAST_EXPECT(env.balance(alice, eur) == aliceEURBefore);
            BEAST_EXPECT(env.balance(bob, eur) == bobEURBefore);
        }

        {
            testcase("Partially funded MPT/MPT input offer cannot be consumed for free");

            Env env{*this, features};
            auto const issuerA = Account{"issuerA"};
            auto const issuerB = Account{"issuerB"};

            env.fund(XRP(10'000), issuerA, issuerB, alice, bob);
            env.close();

            MPTTester const usd({.env = env, .issuer = issuerA, .holders = {alice}});
            MPTTester const eur({.env = env, .issuer = issuerB, .holders = {alice, bob}});

            env(pay(issuerB, alice, eur(999'999)));
            env.close();

            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, usd(1), eur(1'000'000)));
            env.close();

            auto const aliceEURBefore = eur.getBalance(alice);
            auto const bobEURBefore = eur.getBalance(bob);

            env(pay(issuerA, bob, eur(1'000'000)),
                Sendmax(usd(1)),
                Path(~eur),
                Txflags(tfNoRippleDirect | tfPartialPayment),
                Ter(tecPATH_DRY));
            env.close();

            // Same zero-input regression as above, but with both legs MPT: the
            // fractional usd (MPT) input rounds to zero. The degraded offer is
            // removed during crossing, the payment goes dry, and tecPATH_DRY
            // leaves the offer in the ledger.
            BEAST_EXPECT(
                env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq))) != nullptr);
            BEAST_EXPECT(env.balance(alice, eur) == eur(aliceEURBefore));
            BEAST_EXPECT(env.balance(bob, eur) == eur(bobEURBefore));
        }

        {
            // The dry cases above never observe the degraded offer actually
            // being removed, because tecPATH_DRY rolls the removal back. Here a
            // second, fully funded offer lets the crossing succeed, so the
            // removal persists: alice's degraded offer is deleted from the
            // book (not taken for free) while carol's good offer fills.
            testcase(
                "Partially funded MPT input offer is removed, not consumed, "
                "when a funded offer crosses");

            Env env{*this, features};
            auto const gw = Account{"gw"};
            auto const carol = Account{"carol"};

            env.fund(XRP(10'000), gw, alice, carol, bob);
            env.close();

            MPTTester const usd({.env = env, .issuer = gw, .holders = {alice, carol, bob}});

            // alice's offer sells 1,000,000 drops for usd(1) but, as in the
            // dry cases above, she can fund only 999,999 drops, so filling the
            // clipped remainder would require a fractional usd (MPT) input that
            // rounds down to zero.
            auto const aliceOfferSeq = env.seq(alice);
            env(offer(alice, usd(1), drops(1'000'000)));
            env.close();

            auto const targetBalance = reserve(env, 2) + drops(999'999);
            auto const drain = env.balance(alice).value().xrp() - targetBalance.value().xrp() -
                env.current()->fees().base;
            env(pay(alice, gw, drops(drain)));
            env.close();

            // carol's same-quality offer is fully funded and provides the
            // legitimate side of the crossing.
            auto const carolOfferSeq = env.seq(carol);
            env(offer(carol, usd(1), drops(1'000'000)));
            env.close();

            // bob needs usd to buy drops.
            env(pay(gw, bob, usd(2)));
            env.close();

            auto const aliceOffer = keylet::offer(alice.id(), SeqProxy::rawSequence(aliceOfferSeq));
            auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
            BEAST_EXPECT(env.le(aliceOffer) != nullptr);
            BEAST_EXPECT(env.le(carolOffer) != nullptr);

            auto const aliceXRPBefore = env.balance(alice);
            auto const bobXRPBefore = env.balance(bob);

            // bob buys drops with usd, wanting more than carol alone supplies so
            // the crossing also reaches alice's offer. carol's offer fills;
            // alice's degraded offer is removed rather than taken for free, so
            // bob receives only carol's 1,000,000 drops and pays only usd(1).
            env(offer(bob, drops(2'000'000), usd(2), tfImmediateOrCancel));
            env.close();

            BEAST_EXPECT(env.le(aliceOffer) == nullptr);
            BEAST_EXPECT(env.le(carolOffer) == nullptr);
            env.require(Offers(alice, 0), Offers(carol, 0), Offers(bob, 0));

            // alice's offer was removed, not consumed: her balances are
            // unchanged and none of her funded 999'999 drops leaked to bob.
            BEAST_EXPECT(env.balance(alice) == aliceXRPBefore);
            BEAST_EXPECT(env.balance(alice, usd) == usd(0));
            BEAST_EXPECT(env.balance(carol, usd) == usd(1));
            BEAST_EXPECT(env.balance(bob, usd) == usd(1));
            BEAST_EXPECT(
                env.balance(bob) == bobXRPBefore + drops(1'000'000) - env.current()->fees().base);
        }
    }

    void
    testDestroyedMPTIssuanceBookInput(FeatureBitset features)
    {
        testcase("Book with destroyed MPT issuance as input");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const gw{"gw"};
        Account const alice{"alice"};
        Account const carol{"carol"};

        Env env{*this, features};
        env.fund(XRP(10'000), issuer, gw, alice, carol);
        env.close();

        auto const usd = gw["USD"];
        env.trust(usd(1'000), alice, carol);
        env(pay(gw, carol, usd(100)));
        env.close();

        MPTTester bond({.env = env, .issuer = issuer, .holders = {carol}});

        // carol buys musd. The offer doesn't add to OutstandingAmount, so the
        // issuer can still destroy the issuance while the offer is on the book.
        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, bond(10), usd(10)));
        env.close();

        bond.destroy();
        env.close();
        BEAST_EXPECT(!env.le(keylet::mptokenIssuance(bond.issuanceID())));

        auto const carolOffer = keylet::offer(carol.id(), SeqProxy::rawSequence(carolOfferSeq));
        BEAST_EXPECT(env.le(carolOffer) != nullptr);

        // The issuer is the strand source, so the musd -> usd BookStep is the
        // first step. It's built with no MaximumAmount cap because the
        // issuance is gone, then its check() rejects the missing issuance.
        env(pay(issuer, alice, usd(10)),
            Sendmax(bond(10)),
            Path(~usd),
            Txflags(tfNoRippleDirect),
            Ter(tecOBJECT_NOT_FOUND));
        env.close();

        BEAST_EXPECT(env.le(carolOffer) != nullptr);
        BEAST_EXPECT(env.balance(alice, usd) == usd(0));
        BEAST_EXPECT(env.balance(carol, usd) == usd(100));
    }

    void
    testInsufficientReserve(FeatureBitset features)
    {
        testcase("Insufficient Reserve");

        // If an account places an offer and its balance
        // *before* the transaction began isn't high enough
        // to meet the reserve *after* the transaction runs,
        // then no offer should go on the books but if the
        // offer partially or fully crossed the tx succeeds.

        using namespace jtx;

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};

        auto const xrpOffer = XRP(1'000);

        // No crossing:
        {
            Env env{*this, features};

            env.fund(XRP(1'000'000), gw);

            auto const f = env.current()->fees().base;
            auto const r = reserve(env, 0);

            env.fund(r + f, alice);

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

            auto const usdOffer = usd(1'000);

            env(pay(gw, alice, usdOffer), Ter(tesSUCCESS));
            env(offer(alice, xrpOffer, usdOffer), Ter(tecINSUF_RESERVE_OFFER));

            env.require(Balance(alice, r - f), Owners(alice, 1));
        }

        // Partial cross:
        {
            Env env{*this, features};

            env.fund(XRP(1'000'000), gw);

            auto const f = env.current()->fees().base;
            auto const r = reserve(env, 0);

            env.fund(r + f, alice);
            env.fund(r + 2 * f + xrpOffer, bob);

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

            auto const usdOffer = usd(1'000);
            auto const usdOffer2 = usd(500);
            auto const xrpOffer2 = XRP(500);

            env(offer(bob, usdOffer2, xrpOffer2), Ter(tesSUCCESS));

            env(pay(gw, alice, usdOffer), Ter(tesSUCCESS));
            env(offer(alice, xrpOffer, usdOffer), Ter(tesSUCCESS));

            env.require(
                Balance(alice, r - f + xrpOffer2),
                Balance(alice, usdOffer2),
                Owners(alice, 1),
                Balance(bob, r + xrpOffer2),
                Balance(bob, usdOffer2),
                Owners(bob, 1));
        }

        // Account has enough reserve as is, but not enough
        // if an offer were added. Attempt to sell MPTs to
        // buy XRP. If it fully crosses, we succeed.
        {
            Env env{*this, features};

            env.fund(XRP(1'000'000), gw);

            auto const f = env.current()->fees().base;
            auto const r = reserve(env, 0);

            env.fund(r + f, alice);

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

            auto const usdOffer = usd(1'000);
            auto const usdOffer2 = usd(500);
            auto const xrpOffer2 = XRP(500);

            env.fund(r + f + xrpOffer, bob, carol);
            env(offer(bob, usdOffer2, xrpOffer2), Ter(tesSUCCESS));
            env(offer(carol, usdOffer, xrpOffer), Ter(tesSUCCESS));

            env(pay(gw, alice, usdOffer), Ter(tesSUCCESS));
            env(offer(alice, xrpOffer, usdOffer), Ter(tesSUCCESS));

            env.require(
                Balance(alice, r - f + xrpOffer),
                Balance(alice, usd(0)),
                Owners(alice, 1),
                Balance(bob, r + xrpOffer2),
                Balance(bob, usdOffer2),
                Owners(bob, 1),
                Balance(carol, r + xrpOffer2),
                Balance(carol, usdOffer2),
                Owners(carol, 2));
        }
    }

    // Helper function that returns the Offers on an account.
    static std::vector<SLE::const_pointer>
    offersOnAccount(jtx::Env& env, jtx::Account account)
    {
        std::vector<SLE::const_pointer> result;
        forEachItem(*env.current(), account, [&result](SLE::ConstRef sle) {
            if (sle->getType() == ltOFFER)
                result.push_back(sle);
        });
        return result;
    }

    void
    testFillModes(FeatureBitset features)
    {
        testcase("Fill Modes");

        using namespace jtx;

        auto const startBalance = XRP(1'000'000);
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        // Fill or Kill - unless we fully cross, just charge a fee and don't
        // place the offer on the books.  But also clean up expired offers
        // that are discovered along the way.
        //
        {
            Env env{*this, features};

            auto const f = env.current()->fees().base;

            env.fund(startBalance, gw, alice, bob);

            MPTTester musd({.env = env, .issuer = gw});
            MPT const usd = musd["USD"];

            // bob creates an offer that expires before the next ledger close.
            env(offer(bob, usd(500), XRP(500)),
                Json(sfExpiration.fieldName, lastClose(env) + 1),
                Ter(tesSUCCESS));

            // The offer expires (it's not removed yet).
            env.close();
            env.require(Owners(bob, 1), Offers(bob, 1));

            // bob creates the offer that will be crossed.
            env(offer(bob, usd(500), XRP(500)), Ter(tesSUCCESS));
            env.close();
            env.require(Owners(bob, 2), Offers(bob, 2));

            musd.authorize({.account = alice});
            env(pay(gw, alice, usd(1'000)), Ter(tesSUCCESS));

            // Order that can't be filled but will remove bob's expired offer:
            env(offer(alice, XRP(1'000), usd(1'000)), Txflags(tfFillOrKill), Ter(tecKILLED));

            env.require(
                Balance(alice, startBalance - (f * 2)),
                Balance(alice, usd(1'000)),
                Owners(alice, 1),
                Offers(alice, 0),
                Balance(bob, startBalance - (f * 2)),
                Balance(bob, usd(kNone)),
                Owners(bob, 1),
                Offers(bob, 1));

            // Order that can be filled
            env(offer(alice, XRP(500), usd(500)), Txflags(tfFillOrKill), Ter(tesSUCCESS));

            env.require(
                Balance(alice, startBalance - (f * 3) + XRP(500)),
                Balance(alice, usd(500)),
                Owners(alice, 1),
                Offers(alice, 0),
                Balance(bob, startBalance - (f * 2) - XRP(500)),
                Balance(bob, usd(500)),
                Owners(bob, 1),
                Offers(bob, 0));
        }

        // Immediate or Cancel - cross as much as possible
        // and add nothing on the books:
        {
            Env env{*this, features};

            auto const f = env.current()->fees().base;

            env.fund(startBalance, gw, alice, bob);

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

            env(pay(gw, alice, usd(1'000)), Ter(tesSUCCESS));

            // No cross:
            {
                env(offer(alice, XRP(1'000), usd(1000)),
                    Txflags(tfImmediateOrCancel),
                    Ter(tecKILLED));
            }

            env.require(
                Balance(alice, startBalance - f - f),
                Balance(alice, usd(1000)),
                Owners(alice, 1),
                Offers(alice, 0));

            // Partially cross:
            env(offer(bob, usd(50), XRP(50)), Ter(tesSUCCESS));
            env(offer(alice, XRP(1000), usd(1000)), Txflags(tfImmediateOrCancel), Ter(tesSUCCESS));

            env.require(
                Balance(alice, startBalance - f - f - f + XRP(50)),
                Balance(alice, usd(950)),
                Owners(alice, 1),
                Offers(alice, 0),
                Balance(bob, startBalance - f - XRP(50)),
                Balance(bob, usd(50)),
                Owners(bob, 1),
                Offers(bob, 0));

            // Fully cross:
            env(offer(bob, usd(50), XRP(50)), Ter(tesSUCCESS));
            env(offer(alice, XRP(50), usd(50)), Txflags(tfImmediateOrCancel), Ter(tesSUCCESS));

            env.require(
                Balance(alice, startBalance - f - f - f - f + XRP(100)),
                Balance(alice, usd(900)),
                Owners(alice, 1),
                Offers(alice, 0),
                Balance(bob, startBalance - f - f - XRP(100)),
                Balance(bob, usd(100)),
                Owners(bob, 1),
                Offers(bob, 0));
        }

        // tfPassive -- place the offer without crossing it.
        {
            Env env(*this, features);

            env.fund(startBalance, gw, alice, bob);
            env.close();

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {bob}});

            env(pay(gw, bob, usd(1'000)));
            env.close();

            env(offer(alice, usd(1'000), XRP(2'000)));
            env.close();

            auto const aliceOffers = offersOnAccount(env, alice);
            BEAST_EXPECT(aliceOffers.size() == 1);
            for (auto const& offerPtr : aliceOffers)
            {
                auto const& offer = *offerPtr;
                BEAST_EXPECT(offer[sfTakerGets] == XRP(2'000));
                BEAST_EXPECT(offer[sfTakerPays] == usd(1'000));
            }

            // bob creates a passive offer that could cross alice's.
            // bob's offer should stay in the ledger.
            env(offer(bob, XRP(2'000), usd(1'000), tfPassive));
            env.close();
            env.require(Offers(alice, 1));

            auto const bobOffers = offersOnAccount(env, bob);
            BEAST_EXPECT(bobOffers.size() == 1);
            for (auto const& offerPtr : bobOffers)
            {
                auto const& offer = *offerPtr;
                BEAST_EXPECT(offer[sfTakerGets] == usd(1'000));
                BEAST_EXPECT(offer[sfTakerPays] == XRP(2'000));
            }

            // It should be possible for gw to cross both of those offers.
            env(offer(gw, XRP(2'000), usd(1'000)));
            env.close();
            env.require(Offers(alice, 0));
            env.require(Offers(gw, 0));
            env.require(Offers(bob, 1));

            env(offer(gw, usd(1'000), XRP(2'000)));
            env.close();
            env.require(Offers(bob, 0));
            env.require(Offers(gw, 0));
        }

        // tfPassive -- cross only offers of better quality.
        {
            Env env(*this, features);

            env.fund(startBalance, gw, "alice", "bob");
            env.close();

            MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {bob}});

            env(pay(gw, "bob", usd(10'000)));
            env(offer("alice", usd(5'000), XRP(1'001)));
            env.close();

            env(offer("alice", usd(5'000), XRP(1'000)));
            env.close();

            auto const aliceOffers = offersOnAccount(env, "alice");
            BEAST_EXPECT(aliceOffers.size() == 2);

            // bob creates a passive offer.  That offer should cross one
            // of alice's (the one with better quality) and leave alice's
            // other offer untouched.
            env(offer("bob", XRP(2'000), usd(10'000), tfPassive));
            env.close();
            env.require(Offers("alice", 1));

            auto const bobOffers = offersOnAccount(env, "bob");
            BEAST_EXPECT(bobOffers.size() == 1);
            for (auto const& offerPtr : bobOffers)
            {
                auto const& offer = *offerPtr;
                BEAST_EXPECT(offer[sfTakerGets] == usd(4'995));
                BEAST_EXPECT(offer[sfTakerPays] == XRP(999));
            }
        }
    }

    void
    testMPTAMMLimitQualityRounding(FeatureBitset features)
    {
        testcase("MPT AMM limitQuality checks rounded integral output");

        using namespace jtx;

        Account const gw{"gateway"};
        Account const alice{"alice"};
        Account const bob{"bob"};

        // IOC used to reject the AMM strand with tecKILLED.  The continuous
        // limitQuality target is about 32.88 MPT; rounding to nearest requested
        // 33 MPT and made the realized AMM quality miss Bob's limit.  The
        // discrete fallback takes the largest satisfying integer output: 32.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPTTester const btc({
                .env = env,
                .issuer = gw,
                .holders = {alice, bob},
                .pay = 100'000,
                .flags = kMptDexFlags,
            });
            AMM const amm(env, alice, XRP(100), btc(1'000));

            auto const bobBTCBefore = btc.getBalance(bob);
            auto const [xrpBefore, btcBefore, lpBefore] = amm.balances();

            env(offer(bob, btc(100), drops(10'340'000)), Txflags(tfImmediateOrCancel));
            env.close();

            auto const [xrpAfter, btcAfter, lpAfter] = amm.balances();
            BEAST_EXPECT(btc.getBalance(bob) == bobBTCBefore + 32);
            BEAST_EXPECT(xrpAfter > xrpBefore);
            BEAST_EXPECT(btcAfter < btcBefore);
            BEAST_EXPECT(lpAfter == lpBefore);
            BEAST_EXPECT(expectOffers(env, bob, 0));
        }

        // A standard OfferCreate at the same limit used to bypass the AMM and
        // rest unchanged on the book.  It should now take the largest
        // satisfying 32-MPT AMM fill first, then leave only the remainder on
        // the book.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPTTester const btc({
                .env = env,
                .issuer = gw,
                .holders = {alice, bob},
                .pay = 100'000,
                .flags = kMptDexFlags,
            });
            AMM const amm(env, alice, XRP(100), btc(1'000));

            auto const bobBTCBefore = btc.getBalance(bob);
            auto const [xrpBefore, btcBefore, lpBefore] = amm.balances();

            env(offer(bob, btc(100), drops(10'340'000)));
            env.close();

            auto const [xrpAfter, btcAfter, lpAfter] = amm.balances();
            BEAST_EXPECT(btc.getBalance(bob) == bobBTCBefore + 32);
            BEAST_EXPECT(xrpAfter > xrpBefore);
            BEAST_EXPECT(btcAfter < btcBefore);
            BEAST_EXPECT(lpAfter == lpBefore);
            BEAST_EXPECT(expectOffers(env, bob, 1));

            auto const bobOffers = offersOnAccount(env, bob);
            if (BEAST_EXPECT(bobOffers.size() == 1))
            {
                BEAST_EXPECT((*bobOffers[0])[sfTakerPays] != btc(100));
                BEAST_EXPECT((*bobOffers[0])[sfTakerGets] != drops(10'340'000));
            }
        }

        // Mirror the IOC case with the integral output flipped from MPT units
        // to XRP drops.  The same continuous target (~32.88) used to round up
        // to 33 drops and miss limitQuality; the discrete fallback allows the
        // largest satisfying 32-drop AMM fill.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPTTester const btc({
                .env = env,
                .issuer = gw,
                .holders = {alice, bob},
                .pay = 200'000'000,
                .flags = kMptDexFlags,
            });
            AMM const amm(env, alice, drops(1'000), btc(100'000'000));

            auto const bobXRPBefore = env.balance(bob, XRP);
            auto const baseFee = env.current()->fees().base;
            auto const [xrpBefore, btcBefore, lpBefore] = amm.balances();

            env(offer(bob, drops(100), btc(10'340'000)), Txflags(tfImmediateOrCancel));
            env.close();

            auto const [xrpAfter, btcAfter, lpAfter] = amm.balances();
            env.require(Balance(bob, bobXRPBefore + drops(32) - baseFee));
            BEAST_EXPECT(xrpAfter < xrpBefore);
            BEAST_EXPECT(btcAfter > btcBefore);
            BEAST_EXPECT(lpAfter == lpBefore);
            BEAST_EXPECT(expectOffers(env, bob, 0));
        }

        // Mirror the standard OfferCreate case as well.  It should consume the
        // largest satisfying 32-drop AMM fill before leaving only the remainder
        // on the book.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPTTester const btc({
                .env = env,
                .issuer = gw,
                .holders = {alice, bob},
                .pay = 200'000'000,
                .flags = kMptDexFlags,
            });
            AMM const amm(env, alice, drops(1'000), btc(100'000'000));

            auto const bobXRPBefore = env.balance(bob, XRP);
            auto const baseFee = env.current()->fees().base;
            auto const [xrpBefore, btcBefore, lpBefore] = amm.balances();

            env(offer(bob, drops(100), btc(10'340'000)));
            env.close();

            auto const [xrpAfter, btcAfter, lpAfter] = amm.balances();
            env.require(Balance(bob, bobXRPBefore + drops(32) - baseFee));
            BEAST_EXPECT(xrpAfter < xrpBefore);
            BEAST_EXPECT(btcAfter > btcBefore);
            BEAST_EXPECT(lpAfter == lpBefore);
            BEAST_EXPECT(expectOffers(env, bob, 1));

            auto const bobOffers = offersOnAccount(env, bob);
            if (BEAST_EXPECT(bobOffers.size() == 1))
            {
                BEAST_EXPECT((*bobOffers[0])[sfTakerPays] != drops(100));
                BEAST_EXPECT((*bobOffers[0])[sfTakerGets] != btc(10'340'000));
            }
        }
    }

    void
    testMalformed(FeatureBitset features)
    {
        testcase("Malformed Detection");

        using namespace jtx;

        auto const startBalance = XRP(1'000'000);
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};

        Env env{*this, features};

        env.fund(startBalance, gw, alice);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

        // Sell and buy the same asset
        {
            // Alice tries an MPT to MPT order:
            env(pay(gw, alice, usd(1'000)), Ter(tesSUCCESS));
            env(offer(alice, usd(1'000), usd(1'000)), Ter(temREDUNDANT));
            env.require(Owners(alice, 1), Offers(alice, 0));
        }

        // Offers with negative amounts
        {
            env(offer(alice, -usd(1'000), XRP(1'000)), Ter(temBAD_AMOUNT));
            env.require(Owners(alice, 1), Offers(alice, 0));
        }

        // Bad MPT
        {
            auto const bad = MPT(badMPT());

            env(offer(alice, XRP(1'000), bad(1'000)), Ter(temBAD_CURRENCY));
            env.require(Owners(alice, 1), Offers(alice, 0));
        }
    }

    void
    testExpiration(FeatureBitset features)
    {
        testcase("Offer Expiration");

        using namespace jtx;

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        auto const startBalance = XRP(1'000'000);
        auto const xrpOffer = XRP(1'000);

        Env env{*this, features};

        env.fund(startBalance, gw, alice, bob);
        env.close();

        auto const f = env.current()->fees().base;

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});
        auto const usdOffer = usd(1'000);

        env(pay(gw, alice, usdOffer), Ter(tesSUCCESS));
        env.close();
        env.require(
            Balance(alice, startBalance - f),
            Balance(alice, usdOffer),
            Offers(alice, 0),
            Owners(alice, 1));

        // Place an offer that should have already expired.
        env(offer(alice, xrpOffer, usdOffer),
            Json(sfExpiration.fieldName, lastClose(env)),
            Ter(TER{tecEXPIRED}));

        env.require(
            Balance(alice, startBalance - f - f),
            Balance(alice, usdOffer),
            Offers(alice, 0),
            Owners(alice, 1));
        env.close();

        // Add an offer that expires before the next ledger close
        env(offer(alice, xrpOffer, usdOffer),
            Json(sfExpiration.fieldName, lastClose(env) + 1),
            Ter(tesSUCCESS));
        env.require(
            Balance(alice, startBalance - f - f - f),
            Balance(alice, usdOffer),
            Offers(alice, 1),
            Owners(alice, 2));

        // The offer expires (it's not removed yet)
        env.close();
        env.require(
            Balance(alice, startBalance - f - f - f),
            Balance(alice, usdOffer),
            Offers(alice, 1),
            Owners(alice, 2));

        // Add offer - the expired offer is removed
        env(offer(bob, usdOffer, xrpOffer), Ter(tesSUCCESS));

        env.require(
            Balance(alice, startBalance - f - f - f),
            Balance(alice, usdOffer),
            Offers(alice, 0),
            Owners(alice, 1),
            Balance(bob, startBalance - f),
            Balance(bob, usd(kNone)),
            Offers(bob, 1),
            Owners(bob, 1));
    }

    void
    testUnfundedCross(FeatureBitset features)
    {
        testcase("Unfunded Crossing");

        using namespace jtx;

        auto const gw = Account{"gateway"};

        auto const xrpOffer = XRP(1'000);

        Env env{*this, features};

        env.fund(XRP(1'000'000), gw);

        // The fee that's charged for transactions
        auto const f = env.current()->fees().base;

        // Account is at the reserve, and will dip below once
        // fees are subtracted.
        env.fund(reserve(env, 0), "alice");
        MPT const usd = MPTTester({.env = env, .issuer = gw});
        auto const usdOffer = usd(1'000);
        env(offer("alice", usdOffer, xrpOffer), Ter(tecUNFUNDED_OFFER));
        env.require(Balance("alice", reserve(env, 0) - f), Owners("alice", 0));

        // Account has just enough for the reserve and the
        // fee.
        env.fund(reserve(env, 0) + f, "bob");
        env(offer("bob", usdOffer, xrpOffer), Ter(tecUNFUNDED_OFFER));
        env.require(Balance("bob", reserve(env, 0)), Owners("bob", 0));

        // Account has enough for the reserve, the fee and
        // the offer, and a bit more, but not enough for the
        // reserve after the offer is placed.
        env.fund(reserve(env, 0) + f + XRP(1), "carol");
        env(offer("carol", usdOffer, xrpOffer), Ter(tecINSUF_RESERVE_OFFER));
        env.require(Balance("carol", reserve(env, 0) + XRP(1)), Owners("carol", 0));

        // Account has enough for the reserve plus one
        // offer, and the fee.
        env.fund(reserve(env, 1) + f, "dan");
        env(offer("dan", usdOffer, xrpOffer), Ter(tesSUCCESS));
        env.require(Balance("dan", reserve(env, 1)), Owners("dan", 1));

        // Account has enough for the reserve plus one
        // offer, the fee and the entire offer amount.
        env.fund(reserve(env, 1) + f + xrpOffer, "eve");
        env(offer("eve", usdOffer, xrpOffer), Ter(tesSUCCESS));
        env.require(Balance("eve", reserve(env, 1) + xrpOffer), Owners("eve", 1));
    }

    void
    testSelfCross(bool usePartner, FeatureBitset features)
    {
        testcase(std::string("Self-crossing") + (usePartner ? ", with partner account" : ""));

        using namespace jtx;
        auto const gw = Account{"gateway"};
        auto const partner = Account{"partner"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};
            env.close();

            env.fund(XRP(10'000), gw);
            auto const usd = issue1({.env = env, .token = "USD", .issuer = gw});
            auto const btc = issue2({.env = env, .token = "BTC", .issuer = gw});
            using TUsd = std::decay_t<decltype(usd)>;
            using TBtc = std::decay_t<decltype(btc)>;
            if (usePartner)
            {
                env.fund(XRP(10'000), partner);
                if constexpr (std::is_same_v<TUsd, IOU>)
                {
                    env(trust(partner, usd(100)));
                }
                else
                {
                    MPTTester musd(env, gw, usd);
                    musd.authorize({.account = partner});
                }
                if constexpr (std::is_same_v<TBtc, IOU>)
                {
                    env(trust(partner, btc(500)));
                }
                else
                {
                    MPTTester mbtc(env, gw, btc);
                    mbtc.authorize({.account = partner});
                }
                env(pay(gw, partner, usd(100)));
                env(pay(gw, partner, btc(500)));
            }
            auto const& accountToTest = usePartner ? partner : gw;

            env.close();
            env.require(Offers(accountToTest, 0));

            // PART 1:
            // we will make two offers that can be used to bridge BTC to USD
            // through XRP
            env(offer(accountToTest, btc(250), XRP(1'000)));
            env.require(Offers(accountToTest, 1));

            // validate that the book now shows a BTC for XRP offer
            BEAST_EXPECT(isOffer(env, accountToTest, btc(250), XRP(1'000)));

            auto const secondLegSeq = env.seq(accountToTest);
            env(offer(accountToTest, XRP(1'000), usd(50)));
            env.require(Offers(accountToTest, 2));

            // validate that the book also shows a XRP for USD offer
            BEAST_EXPECT(isOffer(env, accountToTest, XRP(1'000), usd(50)));

            // now make an offer that will cross and auto-bridge, meaning
            // the outstanding offers will be taken leaving us with none
            env(offer(accountToTest, usd(50), btc(250)));

            auto jrr = getBookOffers(env, usd, btc);
            BEAST_EXPECT(jrr[jss::offers].isArray());
            BEAST_EXPECT(jrr[jss::offers].size() == 0);

            jrr = getBookOffers(env, btc, XRP);
            BEAST_EXPECT(jrr[jss::offers].isArray());
            BEAST_EXPECT(jrr[jss::offers].size() == 0);

            // At this point, all offers are expected to be consumed.
            {
                auto const acctOffers = offersOnAccount(env, accountToTest);

                // No stale offers
                BEAST_EXPECT(acctOffers.empty());
                for (auto const& offerPtr : acctOffers)
                {
                    auto const& offer = *offerPtr;
                    BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
                    BEAST_EXPECT(offer[sfTakerGets] == usd(0));
                    BEAST_EXPECT(offer[sfTakerPays] == XRP(0));
                }
            }

            // cancel that lingering second offer so that it doesn't interfere
            // with the next set of offers we test. This will not be needed once
            // the bridging bug is fixed
            env(offerCancel(accountToTest, secondLegSeq));
            env.require(Offers(accountToTest, 0));

            // PART 2:
            // simple direct crossing  BTC to USD and then USD to BTC which
            // causes the first offer to be replaced
            env(offer(accountToTest, btc(250), usd(50)));
            env.require(Offers(accountToTest, 1));

            // validate that the book shows one BTC for USD offer and no USD for
            // BTC offers
            BEAST_EXPECT(isOffer(env, accountToTest, btc(250), usd(50)));

            jrr = getBookOffers(env, usd, btc);
            BEAST_EXPECT(jrr[jss::offers].isArray());
            BEAST_EXPECT(jrr[jss::offers].size() == 0);

            // this second offer would self-cross directly, so it causes the
            // first offer by the same owner/taker to be removed
            env(offer(accountToTest, usd(50), btc(250)));
            env.require(Offers(accountToTest, 1));

            // validate that we now have just the second offer...the first
            // was removed
            jrr = getBookOffers(env, btc, usd);
            BEAST_EXPECT(jrr[jss::offers].isArray());
            BEAST_EXPECT(jrr[jss::offers].size() == 0);

            BEAST_EXPECT(isOffer(env, accountToTest, usd(50), btc(250)));
        };
        testHelper2TokensMix(test);
    }

    void
    testNegativeBalance(FeatureBitset features)
    {
        // This test creates an offer test for negative balance
        // with transfer fees and miniscule funds.
        testcase("Negative Balance");

        using namespace jtx;
        FeatureBitset const localFeatures = features | fixReducedOffersV2;

        Env env{*this, localFeatures};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        // these *interesting* amounts were taken
        // from the original JS test that was ported here
        auto const gwInitialBalance = drops(1'149'999'730);
        auto const aliceInitialBalance = drops(499'946'999'680);
        auto const bobInitialBalance = drops(10'199'999'920);

        env.fund(gwInitialBalance, gw);
        env.fund(aliceInitialBalance, alice);
        env.fund(bobInitialBalance, bob);

        MPTTester const musd(
            {.env = env, .issuer = gw, .holders = {alice, bob}, .transferFee = 5'000});
        MPT const usd = musd;
        auto const smallAmount = STAmount{usd, 1};

        env(pay(gw, alice, usd(50)));
        env(pay(gw, bob, smallAmount));

        env(offer(alice, usd(50), XRP(150'000)));

        // unfund the offer
        env(pay(alice, gw, usd(50)));

        // verify balances
        auto jrr = ledgerEntryMPT(env, alice, usd);
        // this represents 0 since MPTAmount is a default field
        BEAST_EXPECT(!jrr[jss::node].isMember(sfMPTAmount.fieldName));

        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "1");

        // create crossing offer
        std::uint32_t const bobOfferSeq = env.seq(bob);
        env(offer(bob, XRP(2000), usd(1)));

        // With the rounding introduced by fixReducedOffersV2, bob's
        // offer does not cross alice's offer and goes straight into
        // the ledger.
        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "1");

        json::Value const bobOffer = ledgerEntryOffer(env, bob, bobOfferSeq)[jss::node];
        BEAST_EXPECT(bobOffer[sfTakerGets.jsonName][jss::value] == "1");
        BEAST_EXPECT(bobOffer[sfTakerPays.jsonName] == "2000000000");
    }

    void
    testOfferCrossWithXRP(bool reverseOrder, FeatureBitset features)
    {
        testcase(
            std::string("Offer Crossing with XRP, ") + (reverseOrder ? "Reverse" : "Normal") +
            " order");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(10'000), gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env(pay(gw, alice, usd(500)));

        if (reverseOrder)
            env(offer(bob, usd(1), XRP(4'000)));

        env(offer(alice, XRP(150'000), usd(50)));

        if (!reverseOrder)
            env(offer(bob, usd(1), XRP(4000)));

        // Existing offer pays better than this wants.
        // Fully consume existing offer.
        // Pay 1 USD, get 4000 XRP.

        auto jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "1");
        jrr = ledgerEntryRoot(env, bob);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string(
                (XRP(10000) - XRP(reverseOrder ? 4000 : 3000) - env.current()->fees().base * 2)
                    .xrp()));

        jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "499");
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string(
                (XRP(10000) + XRP(reverseOrder ? 4000 : 3000) - env.current()->fees().base * 2)
                    .xrp()));
    }

    void
    testOfferCrossWithLimitOverride(FeatureBitset features)
    {
        testcase("Offer Crossing with Limit Override");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(100000), gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

        env(pay(gw, alice, usd(500)));

        env(offer(alice, XRP(150'000), usd(50)));
        env(offer(bob, usd(1), XRP(3'000)));

        auto jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "1");
        jrr = ledgerEntryRoot(env, bob);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string((XRP(100'000) - XRP(3'000) - env.current()->fees().base * 1).xrp()));

        jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "499");
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string((XRP(100'000) + XRP(3'000) - env.current()->fees().base * 2).xrp()));
    }

    void
    testOfferAcceptThenCancel(FeatureBitset features)
    {
        testcase("Offer Accept then Cancel.");

        using namespace jtx;

        Env env{*this, features};

        MPT const usd = MPTTester({.env = env, .issuer = env.master});

        auto const nextOfferSeq = env.seq(env.master);
        env(offer(env.master, XRP(500), usd(100)));
        env.close();

        env(offerCancel(env.master, nextOfferSeq));
        BEAST_EXPECT(env.seq(env.master) == nextOfferSeq + 2);

        // ledger_accept, call twice and verify no odd behavior
        env.close();
        env.close();
        BEAST_EXPECT(env.seq(env.master) == nextOfferSeq + 2);
    }

    void
    testCurrencyConversionEntire(FeatureBitset features)
    {
        testcase("Currency Conversion: Entire Offer");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(10'000), gw, alice, bob);
        env.require(Owners(bob, 0));

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env.require(Owners(alice, 1), Owners(bob, 1));

        env(pay(gw, alice, usd(100)));
        auto const bobOfferSeq = env.seq(bob);
        env(offer(bob, usd(100), XRP(500)));

        env.require(Owners(alice, 1), Owners(bob, 2));
        auto jro = ledgerEntryOffer(env, bob, bobOfferSeq);
        BEAST_EXPECT(jro[jss::node][jss::TakerGets] == XRP(500).value().getText());
        BEAST_EXPECT(
            jro[jss::node][jss::TakerPays] == usd(100).value().getJson(JsonOptions::Values::None));

        env(pay(alice, alice, XRP(500)), Sendmax(usd(100)));

        auto jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(!jrr[jss::node].isMember(sfMPTAmount.fieldName));
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string((XRP(10'000) + XRP(500) - env.current()->fees().base * 2).xrp()));

        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "100");

        jro = ledgerEntryOffer(env, bob, bobOfferSeq);
        BEAST_EXPECT(jro[jss::error] == "entryNotFound");
        BEAST_EXPECT(jro[jss::error_code] == RpcEntryNotFound);
        BEAST_EXPECT(jro[jss::error_message] == "Entry not found.");

        env.require(Owners(alice, 1), Owners(bob, 1));
    }

    void
    testCurrencyConversionIntoDebt(FeatureBitset features)
    {
        testcase("Currency Conversion: Offerer Into Debt");

        using namespace jtx;
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};

        auto const test = [&](auto&& issue1, auto&& issue2, auto&& issue3) {
            Env env{*this, features};

            env.fund(XRP(10'000), alice, bob, carol);

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = alice, .holders = {bob}});
            auto const eurc =
                issue2({.env = env, .token = "EUC", .issuer = carol, .holders = {alice}});
            auto const eurb =
                issue3({.env = env, .token = "EUB", .issuer = bob, .holders = {carol}});

            auto const bobOfferSeq = env.seq(bob);
            env(offer(bob, usd(50), eurc(200)), Ter(tecUNFUNDED_OFFER));

            env(offer(alice, eurc(200), usd(50)));

            auto jro = ledgerEntryOffer(env, bob, bobOfferSeq);
            BEAST_EXPECT(jro[jss::error] == "entryNotFound");
            BEAST_EXPECT(jro[jss::error_code] == RpcEntryNotFound);
            BEAST_EXPECT(jro[jss::error_message] == "Entry not found.");
        };
        testHelper3TokensMix(test);
    }

    void
    testCurrencyConversionInParts(FeatureBitset features)
    {
        testcase("Currency Conversion: In Parts");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(10'000), gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env(pay(gw, alice, usd(200)));

        auto const bobOfferSeq = env.seq(bob);
        env(offer(bob, usd(100), XRP(500)));

        env(pay(alice, alice, XRP(200)), Sendmax(usd(100)));

        // The previous payment reduced the remaining offer amount by 200 XRP
        auto jro = ledgerEntryOffer(env, bob, bobOfferSeq);
        BEAST_EXPECT(jro[jss::node][jss::TakerGets] == XRP(300).value().getText());
        BEAST_EXPECT(
            jro[jss::node][jss::TakerPays] == usd(60).value().getJson(JsonOptions::Values::None));

        // the balance between alice and gw is 160 USD..200 less the 40 taken
        // by the offer
        auto jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "160");
        // alice now has 200 more XRP from the payment
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string((XRP(10'000) + XRP(200) - env.current()->fees().base * 2).xrp()));

        // bob got 40 USD from partial consumption of the offer
        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "40");

        // Alice converts USD to XRP which should fail
        // due to PartialPayment.
        env(pay(alice, alice, XRP(600)), Sendmax(usd(100)), Ter(tecPATH_PARTIAL));

        // Alice converts USD to XRP, should succeed because
        // we permit partial payment
        env(pay(alice, alice, XRP(600)), Sendmax(usd(100)), Txflags(tfPartialPayment));

        // Verify the offer was consumed
        jro = ledgerEntryOffer(env, bob, bobOfferSeq);
        BEAST_EXPECT(jro[jss::error] == "entryNotFound");
        BEAST_EXPECT(jro[jss::error_code] == RpcEntryNotFound);
        BEAST_EXPECT(jro[jss::error_message] == "Entry not found.");

        // verify balances look right after the partial payment
        // only 300 XRP should have been payed since that's all
        // that remained in the offer from bob. The alice balance is now
        // 100 USD because another 60 USD were transferred to bob in the second
        // payment
        jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "100");
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            to_string((XRP(10'000) + XRP(200) + XRP(300) - env.current()->fees().base * 4).xrp()));

        // bob now has 100 USD - 40 from the first payment and 60 from the
        // second (partial) payment
        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "100");
    }

    void
    testCrossCurrencyStartXRP(FeatureBitset features)
    {
        testcase("Cross Currency Payment: Start with XRP");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};

        env.fund(XRP(10'000), gw, alice, bob, carol);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {carol, bob}});

        env(pay(gw, carol, usd(500)));

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, XRP(500), usd(50)));

        env(pay(alice, bob, usd(25)), Sendmax(XRP(333)));

        auto jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "25");

        jrr = ledgerEntryMPT(env, carol, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "475");

        auto jro = ledgerEntryOffer(env, carol, carolOfferSeq);
        BEAST_EXPECT(
            jro[jss::node][jss::TakerGets] == usd(25).value().getJson(JsonOptions::Values::None));
        BEAST_EXPECT(jro[jss::node][jss::TakerPays] == XRP(250).value().getText());
    }

    void
    testCrossCurrencyEndXRP(FeatureBitset features)
    {
        testcase("Cross Currency Payment: End with XRP");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};

        env.fund(XRP(10'000), gw, alice, bob, carol);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, carol}});

        env(pay(gw, alice, usd(500)));

        auto const carolOfferSeq = env.seq(carol);
        env(offer(carol, usd(50), XRP(500)));

        env(pay(alice, bob, XRP(250)), Sendmax(usd(333)));

        auto jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "475");

        jrr = ledgerEntryMPT(env, carol, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "25");

        jrr = ledgerEntryRoot(env, bob);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            std::to_string(XRP(10'000).value().mantissa() + XRP(250).value().mantissa()));

        auto jro = ledgerEntryOffer(env, carol, carolOfferSeq);
        BEAST_EXPECT(jro[jss::node][jss::TakerGets] == XRP(250).value().getText());
        BEAST_EXPECT(
            jro[jss::node][jss::TakerPays] == usd(25).value().getJson(JsonOptions::Values::None));
    }

    void
    testCrossCurrencyBridged(FeatureBitset features)
    {
        testcase("Cross Currency Payment: Bridged");

        using namespace jtx;
        auto const gw1 = Account{"gateway_1"};
        auto const gw2 = Account{"gateway_2"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const carol = Account{"carol"};
        auto const dan = Account{"dan"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(10'000), gw1, gw2, alice, bob, carol, dan);

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = gw1, .holders = {alice, carol}});
            auto const eur =
                issue1({.env = env, .token = "EUR", .issuer = gw2, .holders = {bob, dan}});

            env(pay(gw1, alice, usd(500)));
            env(pay(gw2, dan, eur(400)));

            auto const carolOfferSeq = env.seq(carol);
            env(offer(carol, usd(50), XRP(500)));

            auto const danOfferSeq = env.seq(dan);
            env(offer(dan, XRP(500), eur(50)));

            json::Value jtp{json::ValueType::Array};
            jtp[0u][0u][jss::currency] = "XRP";
            env(pay(alice, bob, eur(30)), Json(jss::Paths, jtp), Sendmax(usd(333)));

            BEAST_EXPECT(env.balance(alice, usd) == usd(470));
            BEAST_EXPECT(env.balance(bob, eur) == eur(30));
            BEAST_EXPECT(env.balance(carol, usd) == usd(30));
            BEAST_EXPECT(env.balance(dan, eur) == eur(370));

            auto jro = ledgerEntryOffer(env, carol, carolOfferSeq);
            BEAST_EXPECT(jro[jss::node][jss::TakerGets] == XRP(200).value().getText());
            BEAST_EXPECT(
                jro[jss::node][jss::TakerPays] ==
                usd(20).value().getJson(JsonOptions::Values::None));

            jro = ledgerEntryOffer(env, dan, danOfferSeq);
            BEAST_EXPECT(
                jro[jss::node][jss::TakerGets] ==
                eur(20).value().getJson(JsonOptions::Values::None));
            BEAST_EXPECT(jro[jss::node][jss::TakerPays] == XRP(200).value().getText());
        };
        testHelper2TokensMix(test);
    }

    void
    testBridgedSecondLegDry(FeatureBitset features)
    {
        // At least with Taker bridging, a sensitivity was identified if the
        // second leg goes dry before the first one.  This test exercises that
        // case.
        testcase("Auto Bridged Second Leg Dry");

        using namespace jtx;
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const carol{"carol"};
        Account const gw{"gateway"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env(*this, features);

            env.fund(XRP(100'000'000), alice, bob, carol, gw);
            env.close();

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = gw, .holders = {alice, carol}});
            auto const eur = issue1({.env = env, .token = "EUR", .issuer = gw, .holders = {bob}});

            env(pay(gw, alice, usd(10)));
            env(pay(gw, carol, usd(3)));

            env(offer(alice, eur(2), XRP(1)));
            env(offer(alice, eur(2), XRP(1)));

            env(offer(alice, XRP(1), usd(4)));
            env(offer(carol, XRP(1), usd(3)));
            env.close();

            // Bob offers to buy 10 USD for 10 EUR.
            //  1. He spends 2 EUR taking Alice's auto-bridged offers and
            //     gets 4 USD for that.
            //  2. He spends another 2 EUR taking Alice's last EUR->XRP offer
            //  and
            //     Carol's XRP-USD offer.  He gets 3 USD for that.
            // The key for this test is that Alice's XRP->USD leg goes dry
            // before Alice's EUR->XRP.  The XRP->USD leg is the second leg
            // which showed some sensitivity.
            env(pay(gw, bob, eur(10)));
            env.close();
            env(offer(bob, usd(10), eur(10)));
            env.close();

            env.require(Balance(bob, usd(7)));
            env.require(Balance(bob, eur(6)));
            env.require(Offers(bob, 1));
            env.require(Owners(bob, 3));

            env.require(Balance(alice, usd(6)));
            env.require(Balance(alice, eur(4)));
            env.require(Offers(alice, 0));
            env.require(Owners(alice, 2));

            env.require(Balance(carol, usd(0)));
            env.require(Balance(carol, eur(kNone)));

            env.require(Offers(carol, 0));
            env.require(Owners(carol, 1));
        };
        testHelper2TokensMix(test);
    }

    void
    testOfferFeesConsumeFunds(FeatureBitset features)
    {
        testcase("Offer Fees Consume Funds");

        using namespace jtx;
        auto const gw1 = Account{"gateway_1"};
        auto const gw2 = Account{"gateway_2"};
        auto const gw3 = Account{"gateway_3"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        auto const test = [&](auto&& issue1, auto&& issue2, auto&& issue3) {
            Env env{*this, features};

            // Provide micro amounts to compensate for fees to make results
            // round nice. reserve: Alice has 3 entries in the ledger, via trust
            // lines fees:
            //  1 for each trust limit == 3 (alice < mtgox/amazon/bitstamp) +
            //  1 for payment          == 4
            auto const base = env.current()->fees().base;
            auto const startingXrp =
                XRP(100) + env.current()->fees().accountReserve(3, 1) + base * 4;

            env.fund(startingXrp, gw1, gw2, gw3, alice, bob);
            env.close();

            auto const usD1 =
                issue1({.env = env, .token = "US1", .issuer = gw1, .holders = {alice, bob}});
            auto const usD2 =
                issue2({.env = env, .token = "US2", .issuer = gw2, .holders = {alice, bob}});
            auto const usD3 =
                issue3({.env = env, .token = "US3", .issuer = gw3, .holders = {alice}});

            env(pay(gw1, bob, usD1(500)));

            env(offer(bob, XRP(200), usD1(200)));
            // Alice has 350 fees - a reserve of 50 = 250 reserve = 100
            // available. Ask for more than available to prove reserve works.
            env(offer(alice, usD1(200), XRP(200)));

            BEAST_EXPECT(env.balance(alice, usD1) == usD1(100));
            BEAST_EXPECT(
                env.balance(alice) == STAmount(env.current()->fees().accountReserve(3, 1)));

            BEAST_EXPECT(env.balance(bob, usD1) == usD1(400));
        };
        testHelper3TokensMix(test);
    }

    void
    testOfferCreateThenCross(FeatureBitset features)
    {
        testcase("Offer Create, then Cross");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(10'000), gw, alice, bob);

        MPT const cur =
            MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}, .transferFee = 5'000});

        env(pay(gw, bob, cur(100)));

        env(offer(alice, cur(50'000), XRP(150'000)));
        env(offer(bob, XRP(100), cur(100)));

        auto jrr = ledgerEntryMPT(env, alice, cur);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "34");

        jrr = ledgerEntryMPT(env, bob, cur);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "64");
    }

    void
    testSellFlagBasic(FeatureBitset features)
    {
        testcase("Offer tfSell: Basic Sell");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        auto const startingXrp =
            XRP(100) + env.current()->fees().accountReserve(1, 1) + env.current()->fees().base * 2;

        env.fund(startingXrp, gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env(pay(gw, bob, usd(500)));

        env(offer(bob, XRP(200), usd(200)), Json(jss::Flags, tfSell));
        // Alice has 350 + fees - a reserve of 50 = 250 reserve = 100 available.
        // Alice has 350 + fees - a reserve of 50 = 250 reserve = 100 available.
        // Ask for more than available to prove reserve works.
        env(offer(alice, usd(200), XRP(200)), Json(jss::Flags, tfSell));

        auto jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "100");
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            STAmount(env.current()->fees().accountReserve(1, 1)).getText());

        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "400");
    }

    void
    testSellFlagExceedLimit(FeatureBitset features)
    {
        testcase("Offer tfSell: 2x Sell Exceed Limit");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        auto const startingXrp =
            XRP(100) + env.current()->fees().accountReserve(1, 1) + env.current()->fees().base * 2;

        env.fund(startingXrp, gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env(pay(gw, bob, usd(500)));

        env(offer(bob, XRP(100), usd(200)));
        // Alice has 350 fees - a reserve of 50 = 250 reserve = 100 available.
        // Ask for more than available to prove reserve works.
        // Taker pays 100 USD for 100 XRP.
        // Selling XRP.
        // Will sell all 100 XRP and get more USD than asked for.
        env(offer(alice, usd(100), XRP(100)), Json(jss::Flags, tfSell));

        auto jrr = ledgerEntryMPT(env, alice, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "200");
        jrr = ledgerEntryRoot(env, alice);
        BEAST_EXPECT(
            jrr[jss::node][sfBalance.fieldName] ==
            STAmount(env.current()->fees().accountReserve(1, 1)).getText());

        jrr = ledgerEntryMPT(env, bob, usd);
        BEAST_EXPECT(jrr[jss::node][sfMPTAmount.fieldName] == "300");
    }

    void
    testGatewayCrossCurrency(FeatureBitset features)
    {
        testcase("Client Issue #535: Gateway Cross Currency");

        using namespace jtx;
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            auto const base = env.current()->fees().base;
            auto const startingXrp =
                XRP(100.1) + env.current()->fees().accountReserve(1, 1) + base * 2;

            env.fund(startingXrp, gw, alice, bob);
            env.close();

            auto const xts =
                issue1({.env = env, .token = "XTS", .issuer = gw, .holders = {alice, bob}});
            auto const xxx =
                issue2({.env = env, .token = "XXX", .issuer = gw, .holders = {alice, bob}});
            env.close();

            env(pay(gw, alice, xts(1'000)));
            env(pay(gw, alice, xxx(100)));
            env(pay(gw, bob, xts(1'000)));
            env(pay(gw, bob, xxx(100)));

            env(offer(alice, xts(1'000), xxx(100)));

            // WS client is used here because the RPC client could not
            // be convinced to pass the build_path argument
            auto wsc = makeWSClient(env.app().config());
            json::Value payment;
            payment[jss::secret] = toBase58(generateSeed("bob"));
            payment[jss::id] = env.seq(bob);
            payment[jss::build_path] = true;
            payment[jss::tx_json] = pay(bob, bob, xxx(1));
            payment[jss::tx_json][jss::Sequence] =
                env.current()->read(keylet::account(bob.id()))->getFieldU32(sfSequence);
            payment[jss::tx_json][jss::Fee] = to_string(env.current()->fees().base);
            payment[jss::tx_json][jss::SendMax] =
                xts(15).value().getJson(JsonOptions::Values::None);
            auto jrr = wsc->invoke("submit", payment);
            BEAST_EXPECT(jrr[jss::status] == "success");
            BEAST_EXPECT(jrr[jss::result][jss::engine_result] == "tesSUCCESS");
            if (wsc->version() == 2)
            {
                BEAST_EXPECT(jrr.isMember(jss::jsonrpc) && jrr[jss::jsonrpc] == "2.0");
                BEAST_EXPECT(jrr.isMember(jss::ripplerpc) && jrr[jss::ripplerpc] == "2.0");
                BEAST_EXPECT(jrr.isMember(jss::id) && jrr[jss::id] == 5);
            }

            BEAST_EXPECT(env.balance(alice, xts) == xts(1010));
            BEAST_EXPECT(env.balance(alice, xxx) == xxx(99));

            BEAST_EXPECT(env.balance(bob, xts) == xts(990));
            BEAST_EXPECT(env.balance(bob, xxx) == xxx(101));
        };
        testHelper2TokensMix(test);
    }

    void
    testPartialCross(FeatureBitset features)
    {
        // Test a number of different corner cases regarding adding a
        // possibly crossable offer to an account.  The test is table
        // driven so it should be easy to add or remove tests.
        testcase("Partial Crossing");

        using namespace jtx;

        auto const gw = Account("gateway");

        Env env{*this, features};

        env.fund(XRP(10'000'000), gw);
        env.close();

        auto musd = MPTTester({.env = env, .issuer = gw});
        MPT const usd = musd;

        // The fee that's charged for transactions
        auto const f = env.current()->fees().base;

        // To keep things simple all offers are 1 : 1 for XRP : USD.
        enum class PreAuthType { NoPreAuth, AcctPreAuth };
        struct TestData
        {
            std::string account;      // Account operated on
            STAmount fundXrp;         // Account funded with
            int bookAmount;           // USD -> XRP offer on the books
            PreAuthType preAuth;      // If true, pre-auth MPToken
            int offerAmount;          // Account offers this much XRP -> USD
            TER tec;                  // Returned tec code
            STAmount spentXrp;        // Amount removed from fundXrp
            PrettyAmount balanceUsd;  // Balance on account end
            int offers;               // Offers on account
            int owners;               // Owners on account
            int scale = 1;            // Scale MPT
        };

        // clang-format off
        TestData const tests[]{
            // acct                     fundXrp        bookAmt   preTrust  offerAmt                   tec     spentXrp       balanceUSD offers  owners scale
            {.account="ann",             .fundXrp=reserve(env, 0) + 0 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,               .spentXrp=f, .balanceUsd=usd(      0),    .offers=0, .owners=0},  // Account is at the reserve, and will dip below once fees are subtracted.
            {.account="bev",             .fundXrp=reserve(env, 0) + 1 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,               .spentXrp=f, .balanceUsd=usd(      0),    .offers=0, .owners=0},  // Account has just enough for the reserve and the fee.
            {.account="cam",             .fundXrp=reserve(env, 0) + 2 * f,    .bookAmount=0,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000, .tec=tecINSUF_RESERVE_OFFER,               .spentXrp=f, .balanceUsd=usd(      0),    .offers=0, .owners=0},  // Account has enough for the reserve, the fee and the offer, and a bit more, but not enough for the reserve after the offer is placed.
            {.account="deb",             .fundXrp=reserve(env, 0) + 2 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS,           .spentXrp=2 * f, .balanceUsd=usd(      1),    .offers=0, .owners=1, .scale=100000},  // Account has enough to buy a little USD then the offer runs dry.
            {.account="eve",             .fundXrp=reserve(env, 1) + 0 * f,    .bookAmount=0,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS,               .spentXrp=f, .balanceUsd=usd(      0),    .offers=1, .owners=1},  // No offer to cross
            {.account="flo",             .fundXrp=reserve(env, 1) + 0 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(   1)   + f, .balanceUsd=usd(      1),    .offers=0, .owners=1},
            {.account="gay",             .fundXrp=reserve(env, 1) + 1 * f, .bookAmount=1000,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(  50)   + f, .balanceUsd=usd(     50),    .offers=0, .owners=1},
            {.account="hye", .fundXrp=XRP(1000)                   + 1 * f, .bookAmount=1000,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 800)   + f, .balanceUsd=usd(    800),    .offers=0, .owners=1},
            {.account="ivy", .fundXrp=XRP(   1) + reserve(env, 1) + 1 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(   1)   + f, .balanceUsd=usd(      1),    .offers=0, .owners=1},
            {.account="joy", .fundXrp=XRP(   1) + reserve(env, 2) + 1 * f,    .bookAmount=1,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(   1)   + f, .balanceUsd=usd(      1),    .offers=1, .owners=2},
            {.account="kim", .fundXrp=XRP( 900) + reserve(env, 2) + 1 * f,  .bookAmount=999,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 999)   + f, .balanceUsd=usd(    999),    .offers=0, .owners=1},
            {.account="liz", .fundXrp=XRP( 998) + reserve(env, 0) + 1 * f,  .bookAmount=999,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 998)   + f, .balanceUsd=usd(    998),    .offers=0, .owners=1},
            {.account="meg", .fundXrp=XRP( 998) + reserve(env, 1) + 1 * f,  .bookAmount=999,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 999)   + f, .balanceUsd=usd(    999),    .offers=0, .owners=1},
            {.account="nia", .fundXrp=XRP( 998) + reserve(env, 2) + 1 * f,  .bookAmount=999,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 999)   + f, .balanceUsd=usd(    999),    .offers=1, .owners=2},
            {.account="ova", .fundXrp=XRP( 999) + reserve(env, 0) + 1 * f, .bookAmount=1000,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 999)   + f, .balanceUsd=usd(    999),    .offers=0, .owners=1},
            {.account="pam", .fundXrp=XRP( 999) + reserve(env, 1) + 1 * f, .bookAmount=1000,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(1000)   + f, .balanceUsd=usd(   1000),    .offers=0, .owners=1},
            {.account="rae", .fundXrp=XRP( 999) + reserve(env, 2) + 1 * f, .bookAmount=1000,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(1000)   + f, .balanceUsd=usd(   1000),    .offers=0, .owners=1},
            {.account="sue", .fundXrp=XRP(1000) + reserve(env, 2) + 1 * f,    .bookAmount=0,   .preAuth=PreAuthType::NoPreAuth, .offerAmount=1000,             .tec=tesSUCCESS,               .spentXrp=f, .balanceUsd=usd(      0),    .offers=1, .owners=1},
            //---------------- Pre-created MPT ---------------------
            // Unlike from IOU, an issuer can't pre-create MPToken for an account (see similar tests in Offer_test.cpp)
            {.account="ned",             .fundXrp=reserve(env, 1) + 0 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="ole",             .fundXrp=reserve(env, 1) + 1 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="pat",             .fundXrp=reserve(env, 1) + 2 * f,    .bookAmount=0, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="quy",             .fundXrp=reserve(env, 1) + 2 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,      .tec=tecUNFUNDED_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="ron",             .fundXrp=reserve(env, 1) + 3 * f,    .bookAmount=0, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000, .tec=tecINSUF_RESERVE_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="syd",             .fundXrp=reserve(env, 1) + 3 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,             .tec=tesSUCCESS,           .spentXrp=3 * f, .balanceUsd=usd(      1),    .offers=0, .owners=1, .scale=100000},
            {.account="ted", .fundXrp=XRP(  20) + reserve(env, 1) + 2 * f, .bookAmount=1000, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP(20) + 2 * f, .balanceUsd=usd(     20),    .offers=0, .owners=1},
            {.account="uli",             .fundXrp=reserve(env, 2) + 0 * f,    .bookAmount=0, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000, .tec=tecINSUF_RESERVE_OFFER,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=0, .owners=1},
            {.account="vic",             .fundXrp=reserve(env, 2) + 0 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 1) + 2 * f, .balanceUsd=usd(      1),    .offers=0, .owners=1},
            {.account="wes",             .fundXrp=reserve(env, 2) + 1 * f,    .bookAmount=0, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,             .tec=tesSUCCESS,           .spentXrp=2 * f, .balanceUsd=usd(      0),    .offers=1, .owners=2},
            {.account="xan",             .fundXrp=reserve(env, 2) + 1 * f,    .bookAmount=1, .preAuth=PreAuthType::AcctPreAuth, .offerAmount=1000,             .tec=tesSUCCESS, .spentXrp=XRP( 1) + 2 * f, .balanceUsd=usd(      1),    .offers=1, .owners=2},
        };
        // clang-format on

        for (auto const& t : tests)
        {
            auto const acct = Account(t.account);
            env.fund(t.fundXrp, acct);
            env.close();

            // Make sure gateway has no current offers.
            env.require(Offers(gw, 0));

            // The gateway optionally creates an offer that would be crossed.
            auto const book = t.bookAmount;
            if (book != 0)
                env(offer(gw, XRP(book), usd(book * t.scale)));
            env.close();
            std::uint32_t const gwOfferSeq = env.seq(gw) - 1;

            // Optionally pre-authorize MPT for acct.
            // Note this is not really part of the test, so we expect there
            // to be enough XRP reserve for acct to create the trust line.
            if (t.preAuth == PreAuthType::AcctPreAuth)
                musd.authorize({.account = acct});
            env.close();

            {
                // Acct creates an offer.  This is the heart of the test.
                auto const acctOffer = t.offerAmount;
                env(offer(acct, usd(acctOffer * t.scale), XRP(acctOffer)), Ter(t.tec));
                env.close();
            }
            std::uint32_t const acctOfferSeq = env.seq(acct) - 1;

            auto const expBalanceUsd = [&] {
                if (t.scale == 1)
                    return t.balanceUsd;
                // crossed offer has XRP available balance of 1 fee
                // mpt to XRP ratio is 10
                return usd(f.value() / 10);
            }();
            BEAST_EXPECT(env.balance(acct, usd) == expBalanceUsd);
            BEAST_EXPECT(env.balance(acct, xrpIssue()) == t.fundXrp - t.spentXrp);
            env.require(Offers(acct, t.offers));
            env.require(Owners(acct, t.owners));

            auto acctOffers = offersOnAccount(env, acct);
            BEAST_EXPECT(acctOffers.size() == t.offers);
            if (!acctOffers.empty() && t.offers != 0)
            {
                auto const& acctOffer = *acctOffers.front();

                auto const leftover = t.offerAmount - t.bookAmount;
                BEAST_EXPECT(acctOffer[sfTakerGets] == XRP(leftover));
                BEAST_EXPECT(acctOffer[sfTakerPays] == usd(leftover));
            }

            if (t.preAuth == PreAuthType::NoPreAuth)
            {
                if (t.balanceUsd.value().signum() != 0)
                {
                    // Verify the correct contents of MPT
                    BEAST_EXPECT(env.balance(acct, usd) == expBalanceUsd);
                }
                else
                {
                    // Verify that no MPT was created.
                    auto const sle = env.le(keylet::mptoken(usd.issuanceID, acct));
                    BEAST_EXPECT(!sle);
                }
            }

            // Give the next loop a clean slate by canceling any left-overs
            // in the offers.
            env(offerCancel(acct, acctOfferSeq));
            env(offerCancel(gw, gwOfferSeq));
            env.close();
        }
    }

    void
    testXRPDirectCross(FeatureBitset features)
    {
        testcase("XRP Direct Crossing");

        using namespace jtx;

        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        Env env{*this, features};

        env.fund(XRP(1'000'000), gw, bob);
        env.close();

        // The fee that's charged for transactions.
        auto const fee = env.current()->fees().base;

        // alice's account has enough for the reserve, one trust line plus two
        // offers, and two fees.
        env.fund(reserve(env, 2) + fee * 2, alice);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

        auto const usdOffer = usd(1'000);
        auto const xrpOffer = XRP(1'000);

        env(pay(gw, alice, usdOffer));
        env.close();
        env.require(Balance(alice, usdOffer), Offers(alice, 0), Offers(bob, 0));

        // The scenario:
        //   o alice has USD but wants XRP.
        //   o bob has XRP but wants USD.
        auto const aliceXRP = env.balance(alice);
        auto const bobsXRP = env.balance(bob);

        env(offer(alice, xrpOffer, usdOffer));
        env.close();
        env(offer(bob, usdOffer, xrpOffer));

        env.close();
        env.require(
            Balance(alice, usd(0)),
            Balance(bob, usdOffer),
            Balance(alice, aliceXRP + xrpOffer - fee),
            Balance(bob, bobsXRP - xrpOffer - fee),
            Offers(alice, 0),
            Offers(bob, 0));

        BEAST_EXPECT(env.balance(bob, usd) == usdOffer);

        // Make two more offers that leave one of the offers non-dry.
        env(offer(alice, usd(999), XRP(999)));
        env(offer(bob, xrpOffer, usdOffer));

        env.close();
        env.require(Balance(alice, usd(999)));
        env.require(Balance(bob, usd(1)));
        env.require(Offers(alice, 0));
        BEAST_EXPECT(env.balance(bob, usd) == usd(1));
        {
            auto const bobsOffers = offersOnAccount(env, bob);
            BEAST_EXPECT(bobsOffers.size() == 1);
            auto const& bobsOffer = *bobsOffers.front();

            BEAST_EXPECT(bobsOffer[sfLedgerEntryType] == ltOFFER);
            BEAST_EXPECT(bobsOffer[sfTakerGets] == usd(1));
            BEAST_EXPECT(bobsOffer[sfTakerPays] == XRP(1));
        }
    }

    void
    testDirectCross(FeatureBitset features)
    {
        testcase("Direct Crossing");

        using namespace jtx;
        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(1000000), gw);
            env.close();

            // The fee that's charged for transactions.
            auto const fee = env.current()->fees().base;

            // Each account has enough for the reserve, two MPT's, one
            // offer, and two fees.
            env.fund(reserve(env, 3) + fee * 3, alice);
            env.fund(reserve(env, 3) + fee * 2, bob);
            env.close();

            auto const usd = issue1({.env = env, .token = "USD", .issuer = gw, .holders = {alice}});
            auto const eur = issue2({.env = env, .token = "EUR", .issuer = gw, .holders = {bob}});

            auto const usdOffer = usd(1'000);
            auto const eurOffer = eur(1'000);

            env(pay(gw, alice, usdOffer));
            env(pay(gw, bob, eurOffer));
            env.close();

            env.require(Balance(alice, usdOffer), Balance(bob, eurOffer));

            // The scenario:
            //   o alice has USD but wants EUR.
            //   o bob has EUR but wants USD.
            env(offer(alice, eurOffer, usdOffer));
            env(offer(bob, usdOffer, eurOffer));

            env.close();
            env.require(
                Balance(alice, eurOffer), Balance(bob, usdOffer), Offers(alice, 0), Offers(bob, 0));

            // Alice's offer crossing created a default EUR trustline and
            // Bob's offer crossing created a default USD trustline:
            BEAST_EXPECT(env.balance(alice, eur) == eurOffer);
            BEAST_EXPECT(env.balance(bob, usd) == usdOffer);

            // Make two more offers that leave one of the offers non-dry.
            // Guarantee the order of application by putting a close()
            // between them.
            env(offer(bob, eurOffer, usdOffer));
            env.close();

            env(offer(alice, usd(999), eurOffer));
            env.close();

            env.require(Offers(alice, 0));
            env.require(Offers(bob, 1));

            env.require(Balance(alice, usd(999)));
            env.require(Balance(alice, eur(1)));
            env.require(Balance(bob, usd(1)));
            env.require(Balance(bob, eur(999)));

            {
                auto bobsOffers = offersOnAccount(env, bob);
                if (BEAST_EXPECT(bobsOffers.size() == 1))
                {
                    auto const& bobsOffer = *bobsOffers.front();

                    BEAST_EXPECT(bobsOffer[sfTakerGets] == usd(1));
                    BEAST_EXPECT(bobsOffer[sfTakerPays] == eur(1));
                }
            }

            // alice makes one more offer that cleans out bob's offer.
            env(offer(alice, usd(1), eur(1)));
            env.close();

            env.require(Balance(alice, usd(1'000)));
            env.require(Balance(alice, eur(kNone)));
            env.require(Balance(bob, usd(kNone)));
            env.require(Balance(bob, eur(1'000)));
            env.require(Offers(alice, 0));
            env.require(Offers(bob, 0));

            // The two MPT that were generated by the offers still here
            // Unlike IOU, MPToken is not automatically deleted
            if constexpr (std::is_same_v<std::decay_t<decltype(eur)>, MPT>)
            {
                BEAST_EXPECT(env.le(keylet::mptoken(eur.issuanceID, alice)));
                auto meur = MPTTester(env, gw, eur, {bob});
                // Delete created MPToken to free up reserve
                meur.authorize({.account = alice, .flags = tfMPTUnauthorize});
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(usd)>, MPT>)
            {
                BEAST_EXPECT(env.le(keylet::mptoken(usd.issuanceID, bob)));
                auto musd = MPTTester(env, gw, usd, {alice});
                // Delete created MPToken to free up reserve
                musd.authorize({.account = bob, .flags = tfMPTUnauthorize});
            }

            // Make two more offers that leave one of the offers non-dry. We
            // need to properly sequence the transactions:
            env(offer(alice, eur(999), usdOffer));
            env.close();

            env(offer(bob, usdOffer, eurOffer));
            env.close();

            env.require(Offers(alice, 0));
            env.require(Offers(bob, 0));

            env.require(Balance(alice, usd(0)));
            env.require(Balance(alice, eur(999)));
            env.require(Balance(bob, usd(1'000)));
            env.require(Balance(bob, eur(1)));
        };
        testHelper2TokensMix(test);
    }

    void
    testBridgedCross(FeatureBitset features)
    {
        testcase("Bridged Crossing");

        using namespace jtx;
        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(1'000'000), gw, alice, bob, carol);
            env.close();

            auto const usd = issue1({.env = env, .token = "USD", .issuer = gw, .holders = {alice}});
            auto const eur = issue2({.env = env, .token = "EUR", .issuer = gw, .holders = {carol}});

            auto const usdOffer = usd(1'000);
            auto const eurOffer = eur(1'000);

            env(pay(gw, alice, usdOffer));
            env(pay(gw, carol, eurOffer));
            env.close();

            // The scenario:
            //   o alice has USD but wants XRP.
            //   o bob has XRP but wants EUR.
            //   o carol has EUR but wants USD.
            // Note that carol's offer must come last.  If carol's offer is
            // placed before bob's or alice's, then autobridging will not occur.
            env(offer(alice, XRP(1'000), usdOffer));
            env(offer(bob, eurOffer, XRP(1'000)));
            auto const bobXrpBalance = env.balance(bob);
            env.close();

            // carol makes an offer that partially consumes alice and bob's
            // offers.
            env(offer(carol, usd(400), eur(400)));
            env.close();

            env.require(
                Balance(alice, usd(600)),
                Balance(bob, eur(400)),
                Balance(carol, usd(400)),
                Balance(bob, bobXrpBalance - XRP(400)),
                Offers(carol, 0));
            BEAST_EXPECT(env.balance(bob, eur) == eur(400));
            BEAST_EXPECT(env.balance(carol, usd) == usd(400));
            {
                auto const aliceOffers = offersOnAccount(env, alice);
                BEAST_EXPECT(aliceOffers.size() == 1);
                auto const& aliceOffer = *aliceOffers.front();

                BEAST_EXPECT(aliceOffer[sfLedgerEntryType] == ltOFFER);
                BEAST_EXPECT(aliceOffer[sfTakerGets] == usd(600));
                BEAST_EXPECT(aliceOffer[sfTakerPays] == XRP(600));
            }
            {
                auto const bobsOffers = offersOnAccount(env, bob);
                BEAST_EXPECT(bobsOffers.size() == 1);
                auto const& bobsOffer = *bobsOffers.front();

                BEAST_EXPECT(bobsOffer[sfLedgerEntryType] == ltOFFER);
                BEAST_EXPECT(bobsOffer[sfTakerGets] == XRP(600));
                BEAST_EXPECT(bobsOffer[sfTakerPays] == eur(600));
            }

            // carol makes an offer that exactly consumes alice and bob's
            // offers.
            env(offer(carol, usd(600), eur(600)));
            env.close();

            env.require(
                Balance(alice, usd(0)),
                Balance(bob, eurOffer),
                Balance(carol, usdOffer),
                Balance(bob, bobXrpBalance - XRP(1'000)),
                Offers(bob, 0),
                Offers(carol, 0));
            BEAST_EXPECT(env.balance(bob, eur) == eur(1'000));
            BEAST_EXPECT(env.balance(carol, usd) == usd(1'000));

            // In pre-flow code alice's offer is left empty in the ledger.
            auto const aliceOffers = offersOnAccount(env, alice);
            if (!aliceOffers.empty())
            {
                BEAST_EXPECT(aliceOffers.size() == 1);
                auto const& aliceOffer = *aliceOffers.front();

                BEAST_EXPECT(aliceOffer[sfLedgerEntryType] == ltOFFER);
                BEAST_EXPECT(aliceOffer[sfTakerGets] == usd(0));
                BEAST_EXPECT(aliceOffer[sfTakerPays] == XRP(0));
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testSellOffer(FeatureBitset features)
    {
        // Test a number of different corner cases regarding offer crossing
        // when the tfSell flag is set.  The test is table driven so it
        // should be easy to add or remove tests.
        testcase("Sell Offer");

        using namespace jtx;

        auto const gw = Account("gateway");

        Env env{*this, features};

        env.fund(XRP(10'000'000), gw);

        auto musd = MPTTester({.env = env, .issuer = gw});
        MPT const usd = musd;

        // The fee that's charged for transactions
        auto const f = env.current()->fees().base;

        // To keep things simple all offers are 1 : 1 for XRP : USD.
        struct TestData
        {
            std::string account;  // Account operated on
            STAmount fundXrp;     // XRP acct funded with
            STAmount fundUSD;     // USD acct funded with
            STAmount gwGets;      // gw's offer
            STAmount gwPays;      //
            STAmount acctGets;    // acct's offer
            STAmount acctPays;    //
            TER tec;              // Returned tec code
            STAmount spentXrp;    // Amount removed from fundXrp
            STAmount finalUsd;    // Final USD balance on acct
            int offers;           // Offers on acct
            int owners;           // Owners on acct
            STAmount takerGets;   // Remainder of acct's offer
            STAmount takerPays;   //

            // Constructor with takerGets/takerPays
            TestData(
                std::string&& account,  // Account operated on
                STAmount fundXrp,       // XRP acct funded with
                STAmount fundUsd,       // USD acct funded with
                STAmount gwGets,        // gw's offer
                STAmount gwPays,        //
                STAmount acctGets,      // acct's offer
                STAmount acctPays,      //
                TER tec,                // Returned tec code
                STAmount spentXrp,      // Amount removed from fundXrp
                STAmount finalUsd,      // Final USD balance on acct
                int offers,             // Offers on acct
                int owners,             // Owners on acct
                STAmount takerGets,     // Remainder of acct's offer
                STAmount takerPays)     //
                : account(std::move(account))
                , fundXrp(std::move(fundXrp))
                , fundUSD(std::move(fundUsd))
                , gwGets(std::move(gwGets))
                , gwPays(std::move(gwPays))
                , acctGets(std::move(acctGets))
                , acctPays(std::move(acctPays))
                , tec(tec)
                , spentXrp(std::move(spentXrp))
                , finalUsd(std::move(finalUsd))
                , offers(offers)
                , owners(owners)
                , takerGets(std::move(takerGets))
                , takerPays(std::move(takerPays))
            {
            }

            // Constructor without takerGets/takerPays
            TestData(
                std::string&& account,     // Account operated on
                STAmount const& fundXrp,   // XRP acct funded with
                STAmount const& fundUsd,   // USD acct funded with
                STAmount const& gwGets,    // gw's offer
                STAmount const& gwPays,    //
                STAmount const& acctGets,  // acct's offer
                STAmount const& acctPays,  //
                TER tec,                   // Returned tec code
                STAmount const& spentXrp,  // Amount removed from fundXrp
                STAmount const& finalUsd,  // Final USD balance on acct
                int offers,                // Offers on acct
                int owners)                // Owners on acct
                : TestData(
                      std::move(account),
                      fundXrp,
                      fundUsd,
                      gwGets,
                      gwPays,
                      acctGets,
                      acctPays,
                      tec,
                      spentXrp,
                      finalUsd,
                      offers,
                      owners,
                      STAmount{0},
                      STAmount{0})
            {
            }
        };

        // clang-format off
        TestData const tests[]{
            // acct pays XRP
            // acct                           fundXrp  fundUSD   gwGets   gwPays acctGets acctPays                     tec            spentXrp  finalUSD offers  owners  takerGets  takerPays
            {"ann", XRP(10) + reserve(env, 0) + 1 * f, usd( 0), XRP(10), usd( 5), usd(10), XRP(10), tecINSUF_RESERVE_OFFER, XRP(  0) + (1 * f), usd( 0),      0,      0},
            {"bev", XRP(10) + reserve(env, 1) + 1 * f, usd( 0), XRP(10), usd( 5), usd(10), XRP(10),             tesSUCCESS, XRP(  0) + (1 * f), usd( 0),      1,      1,   XRP(10), usd(10)},
            {"cam", XRP(10) + reserve(env, 0) + 1 * f, usd( 0), XRP(10), usd(10), usd(10), XRP(10),             tesSUCCESS, XRP( 10) + (1 * f), usd(10),      0,      1},
            {"deb", XRP(10) + reserve(env, 0) + 1 * f, usd( 0), XRP(10), usd(20), usd(10), XRP(10),             tesSUCCESS, XRP( 10) + (1 * f), usd(20),      0,      1},
            {"eve", XRP(10) + reserve(env, 0) + 1 * f, usd( 0), XRP(10), usd(20), usd( 5), XRP( 5),             tesSUCCESS, XRP(  5) + (1 * f), usd(10),      0,      1},
            {"flo", XRP(10) + reserve(env, 0) + 1 * f, usd( 0), XRP(10), usd(20), usd(20), XRP(20),             tesSUCCESS, XRP( 10) + (1 * f), usd(20),      0,      1},
            {"gay", XRP(20) + reserve(env, 1) + 1 * f, usd( 0), XRP(10), usd(20), usd(20), XRP(20),             tesSUCCESS, XRP( 10) + (1 * f), usd(20),      0,      1},
            {"hye", XRP(20) + reserve(env, 2) + 1 * f, usd( 0), XRP(10), usd(20), usd(20), XRP(20),             tesSUCCESS, XRP( 10) + (1 * f), usd(20),      1,      2,   XRP(10), usd(10)},
            // acct pays USD
            {"meg",           reserve(env, 1) + 2 * f, usd(10), usd(10), XRP( 5), XRP(10), usd(10), tecINSUF_RESERVE_OFFER, XRP(  0) + (2 * f), usd(10),      0,      1},
            {"nia",           reserve(env, 2) + 2 * f, usd(10), usd(10), XRP( 5), XRP(10), usd(10),             tesSUCCESS, XRP(  0) + (2 * f), usd(10),      1,      2,   usd(10), XRP(10)},
            {"ova",           reserve(env, 1) + 2 * f, usd(10), usd(10), XRP(10), XRP(10), usd(10),             tesSUCCESS, XRP(-10) + (2 * f), usd( 0),      0,      1},
            {"pam",           reserve(env, 1) + 2 * f, usd(10), usd(10), XRP(20), XRP(10), usd(10),             tesSUCCESS, XRP(-20) + (2 * f), usd( 0),      0,      1},
            {"qui",           reserve(env, 1) + 2 * f, usd(10), usd(20), XRP(40), XRP(10), usd(10),             tesSUCCESS, XRP(-20) + (2 * f), usd( 0),      0,      1},
            {"rae",           reserve(env, 2) + 2 * f, usd(10), usd( 5), XRP( 5), XRP(10), usd(10),             tesSUCCESS, XRP( -5) + (2 * f), usd( 5),      1,      2,   usd( 5), XRP( 5)},
            {"sue",           reserve(env, 2) + 2 * f, usd(10), usd( 5), XRP(10), XRP(10), usd(10),             tesSUCCESS, XRP(-10) + (2 * f), usd( 5),      1,      2,   usd( 5), XRP( 5)},
        };
        // clang-format on

        auto const zeroUsd = usd(0);
        for (auto const& t : tests)
        {
            // Make sure gateway has no current offers.
            env.require(Offers(gw, 0));

            auto const acct = Account(t.account);

            env.fund(t.fundXrp, acct);
            env.close();

            // Optionally give acct some USD.  This is not part of the test,
            // so we assume that acct has sufficient USD to cover the reserve
            // on the trust line.
            if (t.fundUSD != zeroUsd)
            {
                musd.authorize({.account = acct});
                env.close();
                env(pay(gw, acct, t.fundUSD));
                env.close();
            }

            env(offer(gw, t.gwGets, t.gwPays));
            env.close();
            std::uint32_t const gwOfferSeq = env.seq(gw) - 1;

            // Acct creates a tfSell offer.  This is the heart of the test.
            env(offer(acct, t.acctGets, t.acctPays, tfSell), Ter(t.tec));
            env.close();
            std::uint32_t const acctOfferSeq = env.seq(acct) - 1;

            // Check results
            BEAST_EXPECT(env.balance(acct, usd) == t.finalUsd);
            BEAST_EXPECT(env.balance(acct, xrpIssue()) == t.fundXrp - t.spentXrp);
            env.require(Offers(acct, t.offers));
            env.require(Owners(acct, t.owners));

            if (t.offers != 0)
            {
                auto const acctOffers = offersOnAccount(env, acct);
                if (!acctOffers.empty())
                {
                    BEAST_EXPECT(acctOffers.size() == 1);
                    auto const& acctOffer = *acctOffers.front();

                    BEAST_EXPECT(acctOffer[sfLedgerEntryType] == ltOFFER);
                    BEAST_EXPECT(acctOffer[sfTakerGets] == t.takerGets);
                    BEAST_EXPECT(acctOffer[sfTakerPays] == t.takerPays);
                }
            }

            // Give the next loop a clean slate by canceling any left-overs
            // in the offers.
            env(offerCancel(acct, acctOfferSeq));
            env(offerCancel(gw, gwOfferSeq));
            env.close();
        }
    }

    void
    testSellWithFillOrKill(FeatureBitset features)
    {
        // Test a number of different corner cases regarding offer crossing
        // when both the tfSell flag and tfFillOrKill flags are set.
        testcase("Combine tfSell with tfFillOrKill");

        using namespace jtx;

        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        Env env{*this, features};

        env.fund(XRP(10'000'000), gw, alice, bob);

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {bob}});

        // bob offers XRP for USD.
        env(pay(gw, bob, usd(100)));
        env.close();
        env(offer(bob, XRP(2'000), usd(20)));
        env.close();
        {
            // alice submits a tfSell | tfFillOrKill offer that does not cross.
            env(offer(alice, usd(21), XRP(2'100), tfSell | tfFillOrKill), Ter(tecKILLED));
            env.close();
            env.require(Balance(alice, usd(kNone)));
            env.require(Offers(alice, 0));
            env.require(Balance(bob, usd(100)));
        }
        {
            // alice submits a tfSell | tfFillOrKill offer that crosses.
            // Even though tfSell is present it doesn't matter this time.
            env(offer(alice, usd(20), XRP(2'000), tfSell | tfFillOrKill));
            env.close();
            env.require(Balance(alice, usd(20)));
            env.require(Offers(alice, 0));
            env.require(Balance(bob, usd(80)));
        }
        {
            // alice submits a tfSell | tfFillOrKill offer that crosses and
            // returns more than was asked for (because of the tfSell flag).
            env(offer(bob, XRP(2'000), usd(20)));
            env.close();
            env(offer(alice, usd(10), XRP(1'500), tfSell | tfFillOrKill));
            env.close();
            env.require(Balance(alice, usd(35)));
            env.require(Offers(alice, 0));
            env.require(Balance(bob, usd(65)));
        }
        {
            // alice submits a tfSell | tfFillOrKill offer that doesn't cross.
            // This would have succeeded with a regular tfSell, but the
            // fillOrKill prevents the transaction from crossing since not
            // all of the offer is consumed.

            // We're using bob's left-over offer for XRP(500), USD(5)
            env(offer(alice, usd(1), XRP(501), tfSell | tfFillOrKill), Ter(tecKILLED));
            env.close();
            env.require(Balance(alice, usd(35)));
            env.require(Offers(alice, 0));
            env.require(Balance(bob, usd(65)));
        }
        {
            // Alice submits a tfSell | tfFillOrKill offer that finishes
            // off the remainder of bob's offer.

            // We're using bob's left-over offer for XRP(500), USD(5)
            env(offer(alice, usd(1), XRP(500), tfSell | tfFillOrKill));
            env.close();
            env.require(Balance(alice, usd(40)));
            env.require(Offers(alice, 0));
            env.require(Balance(bob, usd(60)));
        }
    }

    void
    testTransferRateOffer(FeatureBitset features)
    {
        testcase("Transfer Rate Offer");

        using namespace jtx;
        auto const gw1 = Account("gateway1");

        {
            auto const issuer = Account("issuer");
            auto const sender = Account("sender");
            auto const receiver = Account("receiver");
            auto const seller = Account("seller");
            auto const buyer = Account("buyer");

            Env env{*this, features};
            env.fund(XRP(10'000), issuer, sender, receiver, seller, buyer);
            env.close();

            MPTTester mpt{{
                .env = env,
                .issuer = issuer,
                .holders = {sender, receiver, seller, buyer},
                .transferFee = 100,
            }};
            MPT const token = mpt;

            mpt.pay(issuer, sender, 2'000);
            mpt.pay(issuer, seller, 2'000);

            // A direct holder-to-holder payment of 999 MPT at a 0.1% fee
            // requires 1000 from the sender and burns one MPT.
            env(pay(sender, receiver, token(999)), Ter(tecPATH_PARTIAL));
            env.close();
            env(pay(sender, receiver, token(999)), Sendmax(token(1'000)));
            env.close();

            BEAST_EXPECT(mpt.getBalance(sender) == 1'000);
            BEAST_EXPECT(mpt.getBalance(receiver) == 999);
            BEAST_EXPECT(mpt.getBalance(issuer) == 3'999);

            // CLOB crossing should apply the same fee quantum.  The offer
            // owner pays ceil(999 * 1.001) = 1000, not floor(...) = 999.
            env(offer(seller, XRP(999), token(999)));
            env.close();
            env(offer(buyer, token(999), XRP(999)));
            env.close();

            BEAST_EXPECT(mpt.getBalance(seller) == 1'000);
            BEAST_EXPECT(mpt.getBalance(buyer) == 999);
            BEAST_EXPECT(mpt.getBalance(issuer) == 3'998);
        }

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            // The fee that's charged for transactions.
            auto const fee = env.current()->fees().base;

            env.fund(XRP(100'000), gw1);
            env.close();

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = gw1, .transferFee = 25'000});
            using TUsd = std::decay_t<decltype(usd)>;
            {
                auto const ann = Account("ann");
                auto const bob = Account("bob");
                env.fund(XRP(100) + reserve(env, 2) + (fee * 2), ann, bob);
                env.close();

                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = ann});
                    musd.authorize({.account = bob});
                }
                else
                {
                    env(trust(ann, usd(20'000)));
                    env(trust(bob, usd(20'000)));
                    env.close();
                }

                env(pay(gw1, bob, usd(12'500)));
                env.close();

                // bob offers to sell USD(100) for XRP.  alice takes bob's
                // offer. Notice that although bob only offered USD(100),
                // USD(125) was removed from his account due to the gateway fee.
                //
                // A comparable payment would look like this:
                //   env (pay (bob, alice, USD(100)), Sendmax(USD(125)))
                env(offer(bob, XRP(1), usd(10'000)));
                env.close();

                env(offer(ann, usd(10'000), XRP(1)));
                env.close();

                env.require(Balance(ann, usd(10'000)));
                env.require(Balance(ann, XRP(99) + reserve(env, 2)));
                env.require(Offers(ann, 0));

                env.require(Balance(bob, usd(0)));
                env.require(Balance(bob, XRP(101) + reserve(env, 2)));
                env.require(Offers(bob, 0));
            }
            {
                // Reverse the order, so the offer in the books is to sell XRP
                // in return for USD.  Gateway rate should still apply
                // identically.
                auto const che = Account("che");
                auto const deb = Account("deb");
                env.fund(XRP(100) + reserve(env, 2) + (fee * 2), che, deb);
                env.close();

                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = che});
                    musd.authorize({.account = deb});
                }
                else
                {
                    env(trust(che, usd(20'000)));
                    env(trust(deb, usd(20'000)));
                    env.close();
                }

                env(pay(gw1, deb, usd(12'500)));
                env.close();

                env(offer(che, usd(10'000), XRP(1)));
                env.close();

                env(offer(deb, XRP(1), usd(10'000)));
                env.close();

                env.require(Balance(che, usd(10'000)));
                env.require(Balance(che, XRP(99) + reserve(env, 2)));
                env.require(Offers(che, 0));

                env.require(Balance(deb, usd(0)));
                env.require(Balance(deb, XRP(101) + reserve(env, 2)));
                env.require(Offers(deb, 0));
            }
            {
                auto const eve = Account("eve");
                auto const fyn = Account("fyn");

                env.fund(XRP(20'000) + (fee * 2), eve, fyn);
                env.close();

                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = eve});
                    musd.authorize({.account = fyn});
                }
                else
                {
                    env(trust(eve, usd(20'000)));
                    env(trust(fyn, usd(20'000)));
                    env.close();
                }

                env(pay(gw1, eve, usd(10'000)));
                env(pay(gw1, fyn, usd(10'000)));
                env.close();

                // This test verifies that the amount removed from an offer
                // accounts for the transfer fee that is removed from the
                // account but not from the remaining offer.
                env(offer(eve, usd(1'000), XRP(4'000)));
                env.close();
                std::uint32_t const eveOfferSeq = env.seq(eve) - 1;

                env(offer(fyn, XRP(2'000), usd(500)));
                env.close();

                env.require(Balance(eve, usd(10'500)));
                env.require(Balance(eve, XRP(18'000)));
                auto const evesOffers = offersOnAccount(env, eve);
                BEAST_EXPECT(evesOffers.size() == 1);
                if (!evesOffers.empty())
                {
                    auto const& evesOffer = *evesOffers.front();
                    BEAST_EXPECT(evesOffer[sfLedgerEntryType] == ltOFFER);
                    BEAST_EXPECT(evesOffer[sfTakerGets] == XRP(2'000));
                    BEAST_EXPECT(evesOffer[sfTakerPays] == usd(500));
                }
                env(offerCancel(eve, eveOfferSeq));  // For later tests

                env.require(Balance(fyn, usd(9'375)));
                env.require(Balance(fyn, XRP(22'000)));
                env.require(Offers(fyn, 0));
            }
            // Start messing with two non-native currencies.
            auto const gw2 = Account("gateway2");

            env.fund(XRP(100'000), gw2);
            env.close();

            auto const eur =
                issue2({.env = env, .token = "EUR", .issuer = gw2, .transferFee = 50'000});
            using TEur = std::decay_t<decltype(eur)>;
            {
                // Remove XRP from the equation.  Give the two currencies two
                // different transfer rates so we can see both transfer rates
                // apply in the same transaction.
                auto const gay = Account("gay");
                auto const hal = Account("hal");
                env.fund(reserve(env, 3) + (fee * 3), gay, hal);
                env.close();

                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = gay});
                    musd.authorize({.account = hal});
                }
                else
                {
                    env(trust(gay, usd(20'000)));
                    env(trust(hal, usd(20'000)));
                    env.close();
                }
                if constexpr (std::is_same_v<TEur, MPT>)
                {
                    auto meur = MPTTester(env, gw2, eur);
                    meur.authorize({.account = gay});
                    meur.authorize({.account = hal});
                }
                else
                {
                    env(trust(gay, eur(20'000)));
                    env(trust(hal, eur(20'000)));
                    env.close();
                }

                env(pay(gw1, gay, usd(12'500)));
                env(pay(gw2, hal, eur(150)));
                env.close();

                env(offer(gay, eur(100), usd(10'000)));
                env.close();

                env(offer(hal, usd(10'000), eur(100)));
                env.close();

                env.require(Balance(gay, usd(0)));
                env.require(Balance(gay, eur(100)));
                env.require(Balance(gay, reserve(env, 3)));
                env.require(Offers(gay, 0));

                env.require(Balance(hal, usd(10'000)));
                env.require(Balance(hal, eur(0)));
                env.require(Balance(hal, reserve(env, 3)));
                env.require(Offers(hal, 0));
            }

            {
                // Make sure things work right when we're auto-bridging as well.
                auto const ova = Account("ova");
                auto const pat = Account("pat");
                auto const qae = Account("qae");
                env.fund(XRP(2) + reserve(env, 3) + (fee * 3), ova, pat, qae);
                env.close();

                //   o ova has USD but wants XRP.
                //   o pat has XRP but wants EUR.
                //   o qae has EUR but wants USD.
                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = ova});
                    musd.authorize({.account = pat});
                    musd.authorize({.account = qae});
                }
                else
                {
                    env(trust(ova, usd(20'000)));
                    env(trust(pat, usd(20'000)));
                    env(trust(qae, usd(20'000)));
                    env.close();
                }
                if constexpr (std::is_same_v<TEur, MPT>)
                {
                    auto meur = MPTTester(env, gw2, eur);
                    meur.authorize({.account = ova});
                    meur.authorize({.account = pat});
                    meur.authorize({.account = qae});
                }
                else
                {
                    env(trust(ova, eur(20'000)));
                    env(trust(pat, eur(20'000)));
                    env(trust(qae, eur(20'000)));
                    env.close();
                }

                env(pay(gw1, ova, usd(12'500)));
                env(pay(gw2, qae, eur(150)));
                env.close();

                env(offer(ova, XRP(2), usd(10'000)));
                env(offer(pat, eur(100), XRP(2)));
                env.close();

                env(offer(qae, usd(10'000), eur(100)));
                env.close();

                env.require(Balance(ova, usd(0)));
                env.require(Balance(ova, eur(0)));
                env.require(Balance(ova, XRP(4) + reserve(env, 3)));

                // In pre-flow code ova's offer is left empty in the ledger.
                auto const ovasOffers = offersOnAccount(env, ova);
                if (!ovasOffers.empty())
                {
                    BEAST_EXPECT(ovasOffers.size() == 1);
                    auto const& ovasOffer = *ovasOffers.front();

                    BEAST_EXPECT(ovasOffer[sfLedgerEntryType] == ltOFFER);
                    BEAST_EXPECT(ovasOffer[sfTakerGets] == usd(0));
                    BEAST_EXPECT(ovasOffer[sfTakerPays] == XRP(0));
                }

                env.require(Balance(pat, usd(0)));
                env.require(Balance(pat, eur(100)));
                env.require(Balance(pat, XRP(0) + reserve(env, 3)));
                env.require(Offers(pat, 0));

                env.require(Balance(qae, usd(10'000)));
                env.require(Balance(qae, eur(0)));
                env.require(Balance(qae, XRP(2) + reserve(env, 3)));
                env.require(Offers(qae, 0));
            }
        };
        testHelper2TokensMix(test);

        // Payment trIn: MPT transfer fee must be charged when the payment
        // destination is the MPT issuer and MPT crosses the DEX (1-hop).
        // Bug: rate() returned parity because strandDst_ == MPT issuer.
        // Fix: parity only when this asset IS the final delivered asset.
        {
            auto const gw = Account("gw_tr1");
            auto const alice = Account("alice_tr1");
            auto const bob = Account("bob_tr1");

            Env env{*this, features};
            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPT const usd = MPTTester(
                {.env = env, .issuer = gw, .holders = {alice, bob}, .transferFee = 25'000});

            // alice needs MPT(1250): MPT(1000) to bob's offer + MPT(250) transfer fee (25%)
            env(pay(gw, alice, usd(1'250)));
            // bob's offer: give XRP(1000), want MPT(1000)
            env(offer(bob, usd(1'000), XRP(1'000)));
            env.close();

            // alice pays gw (MPT issuer) XRP(1000) using MPT as source
            // strand: alice -> [MPT/XRP BookStep] -> gw
            // strandDst_ = gw = MPT issuer, strandDeliver_ = XRP
            // trIn = rate(MPT, gw): fix charges 25% (MPT != strandDeliver_)
            env(pay(alice, gw, XRP(1'000)), Path(~XRP), Sendmax(usd(1'250)));
            env.close();

            // alice consumed all MPT(1250): MPT(1000) to bob + MPT(250) fee
            BEAST_EXPECT(env.balance(alice, usd) == usd(0));
            // bob received MPT(1000) net
            BEAST_EXPECT(env.balance(bob, usd) == usd(1'000));
        }

        // Payment trIn (2-hop): MPT transfer fee must be charged when MPT is
        // intermediate and the destination is the MPT issuer.
        // BookStep2(MPT/XRP) prevStep=BookStep1 returns redeems direction
        // (ownerPaysTransferFee_=false for Payment), so trIn applies.
        // Bug: parity because strandDst_ == MPT issuer.
        // Fix: 25% fee because MPT != strandDeliver_(XRP).
        {
            auto const gw = Account("gw_tr2");
            auto const gw2 = Account("gw2_tr2");
            auto const alice = Account("alice_tr2");
            auto const bob = Account("bob_tr2");
            auto const carol = Account("carol_tr2");

            Env env{*this, features};
            env.fund(XRP(10'000), gw, gw2, alice, bob, carol);
            env.close();

            MPT const musd = MPTTester(
                {.env = env, .issuer = gw, .holders = {bob, carol}, .transferFee = 25'000});
            auto const gusd = gw2["USD"];

            env(trust(alice, gusd(10'000)));
            env(trust(bob, gusd(10'000)));
            env.close();

            env(pay(gw2, alice, gusd(1'000)));
            env(pay(gw, bob, musd(1'000)));
            env.close();

            // bob's offer: give MPT(1000), want GUSD(1000)
            env(offer(bob, gusd(1'000), musd(1'000)));
            // carol's offer: give XRP(800), want MPT(800)
            env(offer(carol, musd(800), XRP(800)));
            env.close();

            // Payment: alice GUSD -> [BookStep1: GUSD/MUSD] -> [BookStep2: MUSD/XRP] -> gw XRP
            // strandDst_ = gw = MPT issuer, strandDeliver_ = XRP
            // BookStep2 trIn: fix = 1.25 -> upstream needs MUSD(1000) for carol's MUSD(800) offer
            // => alice must provide full GUSD(1000) to bob's offer; without fix alice only pays
            // GUSD(800)
            env(pay(alice, gw, XRP(800)), Path(~musd), Sendmax(gusd(1'000)));
            env.close();

            // alice spent all GUSD(1000); bug would leave GUSD(200) unspent
            BEAST_EXPECT(env.balance(alice, gusd) == gusd(0));
            // bob gave MPT(1000) and received GUSD(1000)
            BEAST_EXPECT(env.balance(bob, musd) == musd(0));
            // carol received MPT(800) net (MPT(200) went to gw as fee)
            BEAST_EXPECT(env.balance(carol, musd) == musd(800));
        }
    }

    void
    testTransferRateOverflowOffer(FeatureBitset features)
    {
        testcase("Transfer Rate Overflow Offer");

        using namespace jtx;

        auto const issuer = Account("issuer");
        auto const taker = Account("taker");

        {
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            auto constexpr takerFunds = 2'000'000'000'000'000'000LL;
            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {taker},
                .transferFee = 50'000,
                .pay = takerFunds,
                .maxAmt = kMaxMpTokenAmount,
            }};

            // Covers OfferCreate::flowCross() sendMax calculation. A large
            // non-issuer MPT offer with a transfer fee used to overflow in
            // multiplyRound() before the offer could be placed.
            auto constexpr offerAmount = 1'230'000'000'000'000'000LL;
            auto const takerSeq = env.seq(taker);
            env(offer(taker, XRP(1), token(offerAmount)));
            env.close();

            BEAST_EXPECT(
                env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq))) != nullptr);
            BEAST_EXPECT(env.balance(taker, token) == token(takerFunds));
        }

        // Each scenario below targets a BookStep/OfferStream overflow path.
        // The expected behavior is the same in all cases: remove the unusable
        // book tip offer and let the taker's crossing offer remain rather than
        // returning tecINTERNAL with the poison offer still on-ledger.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            MPTTester const token{
                {.env = env, .issuer = issuer, .holders = {taker}, .transferFee = 10'000}};

            // Covers BookStep::forEachOffer() offer preparation, where
            // ownerGives = mulRatio(ofrAmt.out, transferRateOut) used to
            // overflow for an oversized MPT output with a transfer fee and
            // the ask was removed. The issuer's funds are what it can still
            // issue, so the ask is now clipped to that before the gross-up
            // and is crossed like any partially funded offer.
            std::int64_t const askAmount = 8'500'000'000'000'000'000LL;
            auto const askSeq = env.seq(issuer);
            env(offer(issuer, XRP(1), token(askAmount)));
            env.close();

            auto const askKeylet = keylet::offer(issuer.id(), SeqProxy::rawSequence(askSeq));
            BEAST_EXPECT(env.le(askKeylet) != nullptr);

            auto const takerSeq = env.seq(taker);
            env(offer(taker, token(100), XRP(100)));
            env.close();

            BEAST_EXPECT(env.balance(taker, token) == token(100));
            BEAST_EXPECT(
                env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq))) == nullptr);
            auto const sle = env.le(askKeylet);
            if (BEAST_EXPECT(sle))
                BEAST_EXPECT((*sle)[sfTakerGets] == token(askAmount - 100));
        }

        {
            auto const gwA = Account("gatewayA");
            auto const gwB = Account("gatewayB");
            auto const alice = Account("alice");
            auto const mallory = Account("mallory");

            Env env{*this, features};
            env.fund(XRP(10'000), gwA, gwB, alice, mallory);
            env.close();

            MPTTester const tokenA{
                {.env = env, .issuer = gwA, .holders = {alice, mallory}, .transferFee = 50'000}};

            MPTTester const tokenB{{.env = env, .issuer = gwB, .holders = {alice, mallory}}};

            env(pay(gwA, alice, tokenA(1'000)));

            // Covers BookStep::forEachOffer() offer preparation, where
            // stpAmt.in = mulRatio(ofrAmt.in, transferRateIn) overflowed.
            // The MPT/MPT amounts keep the offer quality reachable while
            // applying tokenA's transfer rate overflows the input side. Such
            // an offer can no longer rest (see the fee gross-up scenarios
            // below), so with nothing to cross it is tecKILLED.
            std::int64_t const poisonPays = 6'148'914'691'236'517'205LL;
            std::int64_t const poisonGets = 34'000'000'000'000'000LL;
            env(pay(gwB, mallory, tokenB(poisonGets)));

            auto const poisonSeq = env.seq(mallory);
            env(offer(mallory, tokenA(poisonPays), tokenB(poisonGets)), Ter(tecKILLED));
            env.close();

            auto const poisonKeylet = keylet::offer(mallory.id(), SeqProxy::rawSequence(poisonSeq));
            BEAST_EXPECT(env.le(poisonKeylet) == nullptr);

            auto const aliceSeq = env.seq(alice);
            env(offer(alice, tokenB(1), tokenA(100)));
            env.close();

            BEAST_EXPECT(env.le(poisonKeylet) == nullptr);
            BEAST_EXPECT(
                env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceSeq))) != nullptr);
        }

        {
            // Companion to the transfer-rate overflow cases above. The taker
            // buys ~1.84e18 MPT for XRP(1) against a same-magnitude issuer
            // ask, so BookStep::revImp()'s limitStepOut() reduces the ask by
            // one unit: mulRound(MPT limit, rate, XRP) with a 63-bit MPT
            // operand and an XRP result. That used to take the legacy
            // 16-digit path and overflow; forEachOffer's catch then removed
            // the ask and the taker got tecKILLED (its own rate is
            // unrepresentable, so nothing rested). With Number arithmetic for
            // any MPT operand the ask is crossed like any other offer.
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            MPT const token = MPTTester(
                {.env = env, .issuer = issuer, .holders = {taker}, .maxAmt = kMaxMpTokenAmount});

            env(pay(issuer, taker, token(1)));
            env.close();

            auto const funded = 1'844'674'407'370'955'162LL;
            auto const offerOut = funded + 1;

            auto const askSeq = env.seq(issuer);
            env(offer(issuer, XRP(1), token(offerOut)));
            env.close();

            auto const askKeylet = keylet::offer(issuer.id(), SeqProxy::rawSequence(askSeq));
            BEAST_EXPECT(env.le(askKeylet) != nullptr);

            auto const issuerXRPBefore = env.balance(issuer, XRP);
            auto const takerXRPBefore = env.balance(taker, XRP);
            auto const takerSeq = env.seq(taker);
            auto const fee = env.current()->fees().base;
            env(offer(taker, token(funded), XRP(1)));
            env.close();

            // The taker's bid is filled in full at the ask's price:
            // funded / (funded + 1) XRP rounds up to the whole XRP(1), so the
            // ask is consumed and nothing rests on either side.
            BEAST_EXPECT(env.le(askKeylet) == nullptr);
            BEAST_EXPECT(
                env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq))) == nullptr);
            BEAST_EXPECT(env.balance(issuer, XRP) == issuerXRPBefore + XRP(1));
            BEAST_EXPECT(env.balance(taker, XRP) == takerXRPBefore - XRP(1) - fee);
            BEAST_EXPECT(env.balance(taker, token) == token(1 + funded));
            BEAST_EXPECT(env.seq(taker) == takerSeq + 1);
        }

        {
            auto const maker = Account("maker");

            Env env{*this, features};
            env.fund(XRP(10'000), issuer, maker, taker);
            env.close();

            MPT const token = MPTTester({
                .env = env,
                .issuer = issuer,
                .holders = {maker, taker},
                .maxAmt = kMaxMpTokenAmount,
            });

            // Covers OfferStream::step() filtering. The ask is mostly funded;
            // reducing it to the owner's actual funds inside
            // shouldRmSmallIncreasedQOffer() (an MPT operand with an XRP
            // result) used to overflow and remove the ask before BookStep saw
            // it. It is now a normal partially funded offer.
            auto const funded = 1'844'674'407'370'955'162LL;
            auto const offerOut = funded + 1;
            env(pay(issuer, maker, token(funded)));

            auto const askSeq = env.seq(maker);
            env(offer(maker, XRP(1), token(offerOut)));
            env.close();

            auto const askKeylet = keylet::offer(maker.id(), SeqProxy::rawSequence(askSeq));
            BEAST_EXPECT(env.le(askKeylet) != nullptr);

            auto const takerSeq = env.seq(taker);
            auto const takerXRPBefore = env.balance(taker, XRP);
            auto const fee = env.current()->fees().base;
            env(offer(taker, token(1), XRP(1)));
            env.close();

            // One token at the ask's price is a fraction of a drop, rounded up
            // to one drop. The taker's bid is filled and the ask rests reduced
            // by that token and that drop.
            BEAST_EXPECT(
                env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq))) == nullptr);
            auto const ask = env.le(askKeylet);
            if (BEAST_EXPECT(ask))
            {
                BEAST_EXPECT((*ask)[sfTakerPays] == XRP(1) - drops(1));
                BEAST_EXPECT((*ask)[sfTakerGets] == token(offerOut - 1));
            }
            BEAST_EXPECT(env.balance(maker, token) == token(funded - 1));
            BEAST_EXPECT(env.balance(taker, token) == token(1));
            BEAST_EXPECT(env.balance(taker, XRP) == takerXRPBefore - drops(1) - fee);
        }

        {
            // A bid can't be placed if its fee-grossed TakerPays overflows,
            // but the issuer can raise a mutable transfer fee after the bid
            // rests. Then stpAmt.in = mulRatio(ofrAmt.in, transferRateIn)
            // overflows in BookStep::forEachOffer() and the bid is removed.
            // Run with trace-level logging so removeOffer() emits its
            // "Removing offer with overflowing amount calculation" trace
            // line, which is skipped when logging is above trace severity.
            auto const gwA = Account("gatewayA");
            auto const gwB = Account("gatewayB");
            auto const alice = Account("alice");
            auto const mallory = Account("mallory");

            std::string logs;
            {
                Env env{
                    *this,
                    envconfig(),
                    features,
                    std::make_unique<CaptureLogs>(&logs),
                    beast::Severity::Trace};
                env.fund(XRP(10'000), gwA, gwB, alice, mallory);
                env.close();

                MPTTester tokenA{{.env = env, .issuer = gwA, .holders = {alice, mallory}}};
                MPTTester const tokenB{{.env = env, .issuer = gwB, .holders = {alice, mallory}}};

                std::int64_t const bidPays = 6'148'914'691'236'517'205LL;
                std::int64_t const bidGets = 34'000'000'000'000'000LL;
                env(pay(gwA, alice, tokenA(10'000)));
                env(pay(gwB, mallory, tokenB(bidGets)));
                env.close();

                auto const bidSeq = env.seq(mallory);
                env(offer(mallory, tokenA(bidPays), tokenB(bidGets)));
                env.close();
                auto const bidKeylet = keylet::offer(mallory.id(), SeqProxy::rawSequence(bidSeq));
                BEAST_EXPECT(env.le(bidKeylet) != nullptr);

                tokenA.set({.account = gwA, .transferFee = 50'000});
                env.close();

                auto const aliceSeq = env.seq(alice);
                env(offer(alice, tokenB(1), tokenA(1'000)));
                env.close();

                BEAST_EXPECT(env.le(bidKeylet) == nullptr);
                BEAST_EXPECT(
                    env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceSeq))) != nullptr);
            }
            BEAST_EXPECT(logs.contains("Removing offer with overflowing amount calculation"));
        }

        auto const maxAmt = static_cast<std::int64_t>(kMaxMpTokenAmount);
        // floor(maxAmt / 1.1): the largest amount whose 10% fee gross-up fits.
        std::int64_t const maxGross = 8'384'883'669'867'978'006LL;

        // An MPT amount grossed up by its transfer fee may not fit in an MPT
        // amount.
        //
        // TakerGets: flowCross() grosses up the taker's own TakerGets for
        // sendMax, and that multiply used to throw (tecINTERNAL). It is now
        // capped at the balance and the offer rests. A Payment consumes such an
        // offer normally (the owner's side isn't grossed up there), and so
        // does an OfferCreate taker: BookStep clips ownerGives to the owner's
        // funds before grossing up.
        //
        // TakerPays: every redeeming taker grosses up the bid's whole TakerPays
        // in BookStep, so no taker can take it and it would be removed on the
        // first attempt. Such a bid may still cross, but its remainder isn't
        // placed: tecKILLED if nothing crossed, like an offer with an
        // unrepresentable quality.
        {
            // The reported case: alice holds the whole supply and sells it for
            // a little XRP or USD. The offers rest.
            auto const gw = Account("gw");
            auto const usd = gw["USD"];
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(100'000), issuer, alice, bob, gw);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            env(pay(issuer, alice, token(maxAmt)));
            env.close();

            // A bid for the whole supply can't rest: the taker would pay the
            // fee on top of it. Nothing to cross yet, so tecKILLED.
            env(offer(bob, token(maxAmt), XRP(1)), Ter(tecKILLED));
            env(offer(bob, token(maxGross + 1), XRP(1)), Ter(tecKILLED));
            env.close();
            BEAST_EXPECT(env.ownerCount(bob) == 1);

            auto const seq1 = env.seq(alice);
            env(offer(alice, XRP(1), token(maxAmt)));
            auto const seq2 = env.seq(alice);
            env(offer(alice, usd(1), token(maxAmt)));
            auto const seq3 = env.seq(alice);
            env(offer(alice, XRP(1), token(maxGross + 1)));
            env.close();
            for (auto const seq : {seq1, seq2, seq3})
            {
                BEAST_EXPECT(
                    env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(seq))) != nullptr);
            }
            BEAST_EXPECT(env.balance(alice, token) == token(maxAmt));
            BEAST_EXPECT(env.ownerCount(alice) == 4);
        }

        {
            // The resting whole-supply ask is consumed by a Payment (the fee
            // is charged in the endpoint step, not on the owner's side) and
            // by an OfferCreate taker. alice can't fund the fee on the whole
            // offer, so BookStep clips it to her funds before grossing up,
            // instead of grossing up the whole offer, which overflows.
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const carol = Account("carol");

            Env env{*this, features};
            env.fund(XRP(100'000), issuer, alice, bob, carol);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {alice, bob, carol},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            MPT const mpt = token;
            env(pay(issuer, alice, token(maxAmt)));
            env.close();

            // One drop buys 1e9 units.
            auto const askSeq = env.seq(alice);
            env(offer(alice, drops(9'223'372'036), token(maxAmt)));
            env.close();
            auto const askKeylet = keylet::offer(alice.id(), SeqProxy::rawSequence(askSeq));
            BEAST_EXPECT(env.le(askKeylet) != nullptr);

            std::int64_t const small = 1'000'000'000LL;
            env(pay(bob, carol, token(small)),
                Path(~mpt),
                Sendmax(XRP(100)),
                Txflags(tfNoRippleDirect | tfPartialPayment));
            env.close();
            BEAST_EXPECT(env.balance(carol, token) == token(small));
            BEAST_EXPECT(env.balance(alice, token) == token(maxAmt - small - (small / 10)));
            {
                auto const sle = env.le(askKeylet);
                if (BEAST_EXPECT(sle))
                    BEAST_EXPECT((*sle)[sfTakerGets] == token(maxAmt - small - (small / 10)));
            }

            auto const bidSeq = env.seq(bob);
            env(offer(bob, token(small), drops(2)));
            env.close();
            BEAST_EXPECT(env.balance(bob, token) == token(small));
            BEAST_EXPECT(env.balance(alice, token) == token(maxAmt - (2 * (small + (small / 10)))));
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bidSeq))) == nullptr);
            {
                auto const sle = env.le(askKeylet);
                if (BEAST_EXPECT(sle))
                {
                    BEAST_EXPECT((*sle)[sfTakerGets] == token(maxAmt - (2 * small) - (small / 10)));
                }
            }
        }

        {
            // A holder's ask far above its funds: the fee gross-up of the
            // whole offer (9e18 × 1.1) overflows, but the funded slice
            // (1e12 / 1.1) doesn't. BookStep clips to the funds first, so the
            // ask is crossed instead of removed.
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(100'000), issuer, alice, bob);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            std::int64_t const aliceFunds = 1'000'000'000'000LL;
            env(pay(issuer, alice, token(aliceFunds)));
            env.close();

            // One drop buys 1e9 units.
            std::int64_t const askAmount = 9'000'000'000'000'000'000LL;
            auto const askSeq = env.seq(alice);
            env(offer(alice, drops(9'000'000'000), token(askAmount)));
            env.close();
            auto const askKeylet = keylet::offer(alice.id(), SeqProxy::rawSequence(askSeq));
            BEAST_EXPECT(env.le(askKeylet) != nullptr);

            std::int64_t const small = 1'000'000'000LL;
            auto const bidSeq = env.seq(bob);
            env(offer(bob, token(small), drops(2)));
            env.close();
            BEAST_EXPECT(env.balance(bob, token) == token(small));
            BEAST_EXPECT(env.balance(alice, token) == token(aliceFunds - small - (small / 10)));
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bidSeq))) == nullptr);
            auto const sle = env.le(askKeylet);
            if (BEAST_EXPECT(sle))
                BEAST_EXPECT((*sle)[sfTakerGets] == token(askAmount - small));
        }

        {
            // Control: an ask at the largest amount whose gross-up fits is
            // taken normally. bob buys 1e9 for a couple of drops and alice
            // pays 1e9 plus the 1e8 fee.
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(100'000), issuer, alice, bob);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            env(pay(issuer, alice, token(maxAmt)));
            env.close();

            auto const okSeq = env.seq(alice);
            env(offer(alice, drops(maxGross / 1'000'000'000), token(maxGross)));
            env.close();
            auto const okKeylet = keylet::offer(alice.id(), SeqProxy::rawSequence(okSeq));
            BEAST_EXPECT(env.le(okKeylet) != nullptr);

            std::int64_t const small = 1'000'000'000LL;
            env(offer(bob, token(small), drops(2)));
            env.close();
            BEAST_EXPECT(env.balance(bob, token) == token(small));
            BEAST_EXPECT(env.balance(alice, token) == token(maxAmt - small - (small / 10)));
            auto const sle = env.le(okKeylet);
            if (BEAST_EXPECT(sle))
                BEAST_EXPECT((*sle)[sfTakerGets] == token(maxGross - small));
        }

        {
            // With a resting bid, the whole-supply ask crosses it and the
            // remainder rests. MPT/MPT so the remainder's quality is
            // representable (a 63-bit MPT over a few drops is not).
            auto const gwA = Account("gatewayA");
            auto const gwB = Account("gatewayB");
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(10'000), gwA, gwB, alice, bob);
            env.close();

            MPTTester const tokenA{{
                .env = env,
                .issuer = gwA,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            MPTTester const tokenB{{.env = env, .issuer = gwB, .holders = {alice, bob}}};

            std::int64_t const small = 1'000'000'000LL;
            std::int64_t const bobPays = 20'000'000LL;
            std::int64_t const alicePays = 110'000'000'000'000'000LL;
            env(pay(gwA, alice, tokenA(maxAmt)));
            env(pay(gwB, bob, tokenB(bobPays)));
            env.close();

            env(offer(bob, tokenA(small), tokenB(bobPays)));
            env.close();

            auto const aliceSeq = env.seq(alice);
            env(offer(alice, tokenB(alicePays), tokenA(maxAmt)));
            env.close();
            BEAST_EXPECT(env.balance(bob, tokenA) == tokenA(small));
            BEAST_EXPECT(env.balance(alice, tokenA) == tokenA(maxAmt - small - (small / 10)));
            BEAST_EXPECT(env.balance(alice, tokenB) == tokenB(bobPays));
            auto const sle = env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(aliceSeq)));
            if (BEAST_EXPECT(sle))
            {
                BEAST_EXPECT((*sle)[sfTakerPays] == tokenB(alicePays - bobPays));
                // TakerGets is scaled by the offer's own quality (about 83.85
                // tokenA per tokenB), so it drops by about 1.68e9.
                auto const gets = (*sle)[sfTakerGets].mpt().value();
                BEAST_EXPECT(gets > maxAmt - (2 * small) && gets <= maxAmt - small);
            }
        }

        {
            // The issuer's ask for the whole supply rests too; flowCross()
            // doesn't gross up the issuer's own sendMax at all.
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {taker},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};

            auto const issuerSeq = env.seq(issuer);
            env(offer(issuer, XRP(1), token(maxAmt)));
            env.close();
            BEAST_EXPECT(
                env.le(keylet::offer(issuer.id(), SeqProxy::rawSequence(issuerSeq))) != nullptr);
        }

        {
            // An issuer offer above MaximumAmount is not rejected either. It
            // is a partially funded offer, and fills up to the remaining
            // issuance capacity.
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            MPTTester const token{
                {.env = env, .issuer = issuer, .holders = {taker}, .maxAmt = 1'000}};

            auto const issuerSeq = env.seq(issuer);
            env(offer(issuer, XRP(2), token(2'000)));
            env.close();
            auto const issuerKeylet = keylet::offer(issuer.id(), SeqProxy::rawSequence(issuerSeq));
            BEAST_EXPECT(env.le(issuerKeylet) != nullptr);

            auto const takerXRPBefore = env.balance(taker, XRP);
            auto const fee = env.current()->fees().base;
            auto const takerSeq = env.seq(taker);
            env(offer(taker, token(2'000), XRP(2)));
            env.close();

            // 1,000 units for XRP(1); the exhausted issuer offer is removed and
            // the taker's remainder rests.
            BEAST_EXPECT(env.balance(taker, token) == token(1'000));
            BEAST_EXPECT(env.balance(taker, XRP) == takerXRPBefore - fee - XRP(1));
            BEAST_EXPECT(env.le(issuerKeylet) == nullptr);
            auto const sle = env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq)));
            if (BEAST_EXPECT(sle))
                BEAST_EXPECT((*sle)[sfTakerPays] == token(1'000));
        }

        {
            // No fee: the whole supply can be offered.
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, taker);
            env.close();

            MPTTester const token{{
                .env = env,
                .issuer = issuer,
                .holders = {taker},
                .pay = kMaxMpTokenAmount,
                .maxAmt = kMaxMpTokenAmount,
            }};

            auto const takerSeq = env.seq(taker);
            env(offer(taker, XRP(1), token(maxAmt)));
            env.close();
            BEAST_EXPECT(
                env.le(keylet::offer(taker.id(), SeqProxy::rawSequence(takerSeq))) != nullptr);
        }

        {
            // TakerPays side, MPT/MPT book: bob buys the whole tokenA supply
            // (10% fee) for tokenB. Rejected; the largest amount that fits is
            // accepted.
            auto const gwA = Account("gatewayA");
            auto const gwB = Account("gatewayB");
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(10'000), gwA, gwB, alice, bob);
            env.close();

            MPTTester const tokenA{{
                .env = env,
                .issuer = gwA,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            MPTTester const tokenB{{.env = env, .issuer = gwB, .holders = {alice, bob}}};

            std::int64_t const bobGets = 100'000'000'000'000'000LL;
            env(pay(gwB, bob, tokenB(bobGets)));
            env.close();

            env(offer(bob, tokenA(maxAmt), tokenB(bobGets)), Ter(tecKILLED));
            env(offer(bob, tokenA(maxGross + 1), tokenB(bobGets)), Ter(tecKILLED));
            auto const bobSeq = env.seq(bob);
            env(offer(bob, tokenA(maxGross), tokenB(bobGets)));
            env.close();
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);
            env(offerCancel(bob, bobSeq));
            env.close();

            // With a resting ask the rejected bid crosses it (bob pays no fee
            // as the buyer; alice, the seller, pays 10% on top), and bob's
            // remainder isn't placed.
            env(pay(gwA, alice, tokenA(1'100)));
            env.close();
            env(offer(alice, tokenB(1), tokenA(1'000)));
            env.close();
            auto const crossSeq = env.seq(bob);
            env(offer(bob, tokenA(maxAmt), tokenB(bobGets)));
            env.close();
            BEAST_EXPECT(env.balance(bob, tokenA) == tokenA(1'000));
            BEAST_EXPECT(env.balance(bob, tokenB) == tokenB(bobGets - 1));
            BEAST_EXPECT(env.balance(alice, tokenA) == tokenA(0));
            BEAST_EXPECT(env.balance(alice, tokenB) == tokenB(1));
            BEAST_EXPECT(
                env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(crossSeq))) == nullptr);
        }

        {
            // If the crossing consumes enough of the bid, the remainder's
            // gross-up fits and the remainder rests.
            auto const gwA = Account("gatewayA");
            auto const gwB = Account("gatewayB");
            auto const alice = Account("alice");
            auto const bob = Account("bob");

            Env env{*this, features};
            env.fund(XRP(10'000), gwA, gwB, alice, bob);
            env.close();

            MPTTester const tokenA{{
                .env = env,
                .issuer = gwA,
                .holders = {alice, bob},
                .transferFee = 10'000,
                .maxAmt = kMaxMpTokenAmount,
            }};
            MPTTester const tokenB{{.env = env, .issuer = gwB, .holders = {alice, bob}}};

            // bob bids the whole tokenA supply at about 83.85 tokenA per
            // tokenB. alice asks 1.5e18 tokenA at 100 per tokenB.
            std::int64_t const bobGets = 110'000'000'000'000'000LL;
            std::int64_t const aliceGets = 1'500'000'000'000'000'000LL;
            std::int64_t const alicePays = 15'000'000'000'000'000LL;
            env(pay(gwA, alice, tokenA(maxAmt)));
            env(pay(gwB, bob, tokenB(bobGets)));
            env.close();

            env(offer(alice, tokenB(alicePays), tokenA(aliceGets)));
            env.close();

            auto const bobSeq = env.seq(bob);
            env(offer(bob, tokenA(maxAmt), tokenB(bobGets)));
            env.close();
            BEAST_EXPECT(env.balance(bob, tokenA) == tokenA(aliceGets));
            BEAST_EXPECT(
                env.balance(alice, tokenA) == tokenA(maxAmt - aliceGets - (aliceGets / 10)));
            BEAST_EXPECT(env.balance(alice, tokenB) == tokenB(alicePays));
            // Remainder: TakerPays drops by what bob received, to 7.72e18,
            // whose 10% gross-up fits; TakerGets is rescaled by the bid's
            // quality to about 9.21e16.
            auto const sle = env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq)));
            if (BEAST_EXPECT(sle))
            {
                BEAST_EXPECT((*sle)[sfTakerPays] == tokenA(maxAmt - aliceGets));
                auto const gets = (*sle)[sfTakerGets].mpt().value();
                BEAST_EXPECT(gets > 92'000'000'000'000'000LL && gets < 92'200'000'000'000'000LL);
            }
        }
    }

    void
    testSelfCrossOffer1(FeatureBitset features)
    {
        // The following test verifies some correct but slightly surprising
        // behavior in offer crossing.  The scenario:
        //
        //  o An entity has created one or more offers.
        //  o The entity creates another offer that can be directly crossed
        //    (not autobridged) by the previously created offer(s).
        //  o Rather than self crossing the offers, delete the old offer(s).
        //
        // See a more complete explanation in the comments for
        // BookOfferCrossingStep::limitSelfCrossQuality().
        //
        // Note that, in this particular example, one offer causes several
        // crossable offers (worth considerably more than the new offer)
        // to be removed from the book.
        using namespace jtx;

        auto const gw = Account("gateway");

        Env env{*this, features};

        // The fee that's charged for transactions.
        auto const fee = env.current()->fees().base;
        auto const startBalance = XRP(1'000'000);

        env.fund(startBalance + (fee * 5), gw);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = gw});

        env(offer(gw, usd(60), XRP(600)));
        env.close();
        env(offer(gw, usd(60), XRP(600)));
        env.close();
        env(offer(gw, usd(60), XRP(600)));
        env.close();

        // three offers + MPTokenIssuance
        env.require(Owners(gw, 4));
        env.require(Balance(gw, startBalance + fee));

        auto gwOffers = offersOnAccount(env, gw);
        BEAST_EXPECT(gwOffers.size() == 3);
        for (auto const& offerPtr : gwOffers)
        {
            auto const& offer = *offerPtr;
            BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
            BEAST_EXPECT(offer[sfTakerGets] == XRP(600));
            BEAST_EXPECT(offer[sfTakerPays] == usd(60));
        }

        // Since this offer crosses the first offers, the previous offers
        // will be deleted and this offer will be put on the order book.
        env(offer(gw, XRP(1'000), usd(100)));
        env.close();
        env.require(Owners(gw, 2));
        env.require(Offers(gw, 1));
        env.require(Balance(gw, startBalance));

        gwOffers = offersOnAccount(env, gw);
        BEAST_EXPECT(gwOffers.size() == 1);
        for (auto const& offerPtr : gwOffers)
        {
            auto const& offer = *offerPtr;
            BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
            BEAST_EXPECT(offer[sfTakerGets] == usd(100));
            BEAST_EXPECT(offer[sfTakerPays] == XRP(1'000));
        }
    }

    void
    testSelfCrossOffer2(FeatureBitset features)
    {
        using namespace jtx;

        auto const gw1 = Account("gateway1");
        auto const gw2 = Account("gateway2");
        auto const alice = Account("alice");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            env.fund(XRP(1'000'000), gw1, gw2);
            env.close();

            auto const usd = issue1({.env = env, .token = "USD", .issuer = gw1});
            using TUsd = std::decay_t<decltype(usd)>;
            auto const eur = issue2({.env = env, .token = "EUR", .issuer = gw2});
            using TEur = std::decay_t<decltype(eur)>;

            // The fee that's charged for transactions.
            auto const f = env.current()->fees().base;

            // Test cases
            struct TestData
            {
                std::string acct;    // Account operated on
                STAmount fundXRP;    // XRP acct funded with
                STAmount fundUSD;    // USD acct funded with
                STAmount fundEUR;    // EUR acct funded with
                TER firstOfferTec;   // tec code on first offer
                TER secondOfferTec;  // tec code on second offer
            };

            // clang-format off
            TestData const tests[]{
                // acct                 fundXRP   fundUSD    fundEUR            firstOfferTec           secondOfferTec
                {"ann", reserve(env, 3) + f * 4, usd(1000), eur(1000),             tesSUCCESS,             tesSUCCESS},
                {"bev", reserve(env, 3) + f * 4, usd(   1), eur(1000),             tesSUCCESS,             tesSUCCESS},
                {"cam", reserve(env, 3) + f * 4, usd(1000), eur(   1),             tesSUCCESS,             tesSUCCESS},
                {"deb", reserve(env, 3) + f * 4, usd(   0), eur(   1),             tesSUCCESS,      tecUNFUNDED_OFFER},
                {"eve", reserve(env, 3) + f * 4, usd(   1), eur(   0),      tecUNFUNDED_OFFER,             tesSUCCESS},
                {"flo", reserve(env, 3) +     0, usd(1000), eur(1000), tecINSUF_RESERVE_OFFER, tecINSUF_RESERVE_OFFER},
            };
            //clang-format on

            for (auto const& t : tests)
            {
                auto const acct = Account{t.acct};
                env.fund(t.fundXRP, acct);
                env.close();

                if constexpr (std::is_same_v<TUsd, MPT>)
                {
                    auto musd = MPTTester(env, gw1, usd);
                    musd.authorize({.account = acct});
                }
                else
                {
                    env(trust(acct, usd(1'000)));
                    env.close();
                }
                if constexpr (std::is_same_v<TEur, MPT>)
                {
                    auto meur = MPTTester(env, gw2, eur);
                    meur.authorize({.account = acct});
                }
                else
                {
                    env(trust(acct, eur(1'000)));
                    env.close();
                }

                if (t.fundUSD > usd(0))
                    env(pay(gw1, acct, t.fundUSD));
                if (t.fundEUR > eur(0))
                    env(pay(gw2, acct, t.fundEUR));
                env.close();

                env(offer(acct, usd(500), eur(600)), Ter(t.firstOfferTec));
                env.close();
                std::uint32_t const firstOfferSeq = env.seq(acct) - 1;

                int offerCount = t.firstOfferTec == tesSUCCESS ? 1 : 0;
                env.require(Owners(acct, 2 + offerCount));
                env.require(Balance(acct, t.fundUSD));
                env.require(Balance(acct, t.fundEUR));

                auto acctOffers = offersOnAccount(env, acct);
                BEAST_EXPECT(acctOffers.size() == offerCount);
                for (auto const& offerPtr : acctOffers)
                {
                    auto const& offer = *offerPtr;
                    BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
                    BEAST_EXPECT(offer[sfTakerGets] == eur(600));
                    BEAST_EXPECT(offer[sfTakerPays] == usd(500));
                }

                env(offer(acct, eur(600), usd(500)), Ter(t.secondOfferTec));
                env.close();
                std::uint32_t const secondOfferSeq = env.seq(acct) - 1;

                offerCount = t.secondOfferTec == tesSUCCESS ? 1 : offerCount;
                env.require(Owners(acct, 2 + offerCount));
                env.require(Balance(acct, t.fundUSD));
                env.require(Balance(acct, t.fundEUR));

                acctOffers = offersOnAccount(env, acct);
                BEAST_EXPECT(acctOffers.size() == offerCount);
                for (auto const& offerPtr : acctOffers)
                {
                    auto const& offer = *offerPtr;
                    BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
                    if (offer[sfSequence] == firstOfferSeq)
                    {
                        BEAST_EXPECT(offer[sfTakerGets] == eur(600));
                        BEAST_EXPECT(offer[sfTakerPays] == usd(500));
                    }
                    else
                    {
                        BEAST_EXPECT(offer[sfTakerGets] == usd(500));
                        BEAST_EXPECT(offer[sfTakerPays] == eur(600));
                    }
                }

                // Remove any offers from acct for the next pass.
                env(offerCancel(acct, firstOfferSeq));
                env.close();
                env(offerCancel(acct, secondOfferSeq));
                env.close();
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testSelfCrossOffer(FeatureBitset features)
    {
        testcase("Self Cross Offer");
        testSelfCrossOffer1(features);
        testSelfCrossOffer2(features);
    }

    void
    testSelfIssueOffer(FeatureBitset features)
    {
        // Folks who issue their own currency have, in effect, as many
        // funds as they are trusted for.  This test used to fail because
        // self-issuing was not properly checked.  Verify that it works
        // correctly now.
        using namespace jtx;

        Env env{*this, features};

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const f = env.current()->fees().base;

        env.fund(XRP(50'000) + f, alice, bob);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = bob});

        env(offer(alice, usd(5'000), XRP(50'000)));
        env.close();

        // This offer should take alice's offer up to Alice's reserve.
        env(offer(bob, XRP(50'000), usd(5'000)));
        env.close();

        // alice's offer should have been removed, since she's down to her
        // XRP reserve.
        env.require(Balance(alice, XRP(250)));
        env.require(Owners(alice, 1));
        env.require(MPTokens(alice, 1));

        // However bob's offer should be in the ledger, since it was not
        // fully crossed.
        auto const bobOffers = offersOnAccount(env, bob);
        BEAST_EXPECT(bobOffers.size() == 1);
        for (auto const& offerPtr : bobOffers)
        {
            auto const& offer = *offerPtr;
            BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
            BEAST_EXPECT(offer[sfTakerGets] == usd(25));
            BEAST_EXPECT(offer[sfTakerPays] == XRP(250));
        }
    }

    void
    testDirectToDirectPath(FeatureBitset features)
    {
        // The offer crossing code expects that a DirectStep is always
        // preceded by a BookStep.  In one instance the default path
        // was not matching that assumption.  Here we recreate that case
        // so we can prove the bug stays fixed.
        testcase("Direct to Direct path");

        using namespace jtx;
        auto const ann = Account("ann");
        auto const bob = Account("bob");
        auto const cam = Account("cam");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            auto const fee = env.current()->fees().base;
            env.fund(reserve(env, 4) + (fee * 5), ann, bob, cam);
            env.close();

            auto const aBux = issue1(
                {.env = env, .token = "AUX", .issuer = ann, .holders = {cam}});
            auto const bBux = issue2(
                {.env = env,
                 .token = "BUX",
                 .issuer = bob,
                 .holders = {ann, cam},});

            env(pay(ann, cam, aBux(35)));
            env(pay(bob, cam, bBux(35)));

            env(offer(bob, aBux(30), bBux(30)));
            env.close();

            // cam puts an offer on the books that her upcoming offer could
            // cross. But this offer should be deleted, not crossed, by her
            // upcoming offer.
            env(offer(cam, aBux(29), bBux(30), tfPassive));
            env.close();
            env.require(Balance(cam, aBux(35)));
            env.require(Balance(cam, bBux(35)));
            env.require(Offers(cam, 1));

            // This offer caused the assert.
            env(offer(cam, bBux(30), aBux(30)));
            env.close();

            env.require(Balance(bob, aBux(30)));
            env.require(Balance(cam, aBux(5)));
            env.require(Balance(cam, bBux(65)));
            env.require(Offers(cam, 0));
        };
        testHelper2TokensMix(test);
    }

    void
    testSelfCrossLowQualityOffer(FeatureBitset features)
    {
        // The Flow offer crossing code used to assert if an offer was made
        // for more XRP than the offering account held.  This unit test
        // reproduces that failing case.
        testcase("Self crossing low quality offer");

        using namespace jtx;

        Env env{*this, features};

        auto const ann = Account("ann");
        auto const gw = Account("gateway");

        auto const fee = env.current()->fees().base;
        env.fund(reserve(env, 2) + drops(9999640) + fee, ann);
        env.fund(reserve(env, 2) + (fee * 4), gw);
        env.close();

        MPT const btc = MPTTester(
            {.env = env, .issuer = gw, .holders = {ann}, .transferFee = 2'000});

        env(pay(gw, ann, btc(2'856)));
        env.close();

        env(offer(ann, drops(365'611'702'030), btc(5'713)));
        env.close();

        // This offer caused the assert.
        env(offer(ann, btc(687), drops(20'000'000'000)),
            Ter(tecINSUF_RESERVE_OFFER));
    }

    void
    testOfferInScaling(FeatureBitset features)
    {
        // The Flow offer crossing code had a case where it was not rounding
        // the offer crossing correctly after a partial crossing.  The
        // failing case was found on the network.  Here we add the case to
        // the unit tests.
        testcase("Offer In Scaling");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        auto const fee = env.current()->fees().base;
        env.fund(reserve(env, 2) + drops(400'000'000'000) + fee, alice, bob);
        env.fund(reserve(env, 2) + (fee * 4), gw);
        env.close();

        MPT const cny = MPTTester({.env = env, .issuer = gw, .holders = {bob}});

        env(pay(gw, bob, cny(3'000'000)));
        env.close();

        env(offer(bob, drops(5'400'000'000), cny(2'160'540)));
        env.close();

        // This offer did not round result of partial crossing correctly.
        env(offer(alice, cny(135'620'001), drops(339'000'000'000)));
        env.close();

        auto const aliceOffers = offersOnAccount(env, alice);
        BEAST_EXPECT(aliceOffers.size() == 1);
        for (auto const& offerPtr : aliceOffers)
        {
            auto const& offer = *offerPtr;
            BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
            BEAST_EXPECT(offer[sfTakerGets] == drops(333'599'446'582));
            BEAST_EXPECT(offer[sfTakerPays] == cny(13'3459'461));
        }
    }

    void
    testOfferInScalingWithXferRate(FeatureBitset features)
    {
        // After adding the previous case, there were still failing rounding
        // cases in Flow offer crossing.  This one was because the gateway
        // transfer rate was not being correctly handled.
        testcase("Offer In Scaling With Xfer Rate");

        using namespace jtx;
        auto const gw = Account("gateway");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};

            auto const fee = env.current()->fees().base;
            env.fund(
                reserve(env, 2) + drops(400'000'000'000) + fee,
                alice,
                bob);
            env.fund(reserve(env, 2) + (fee * 4), gw);
            env.close();

            auto const jpy = issue1(
                {.env = env,
                 .token = "JPY",
                 .issuer = gw,
                 .holders = {alice},
                 .limit = kMaxMpTokenAmount,
                 .transferFee = 2'000,});
            auto const btc = issue2(
                {.env = env,
                 .token = "BTC",
                 .issuer = gw,
                 .holders = {bob},
                 .limit = kMaxMpTokenAmount,
                 .transferFee = 2'000,});

            env(pay(gw, alice, jpy(3'699'034'802'280'317)));
            env(pay(gw, bob, btc(115'672'255'914'031'100)));
            env.close();

            env(offer(
                bob, jpy(1'241'913'390'770'747), btc(1'969'825'690'469'254)));
            env.close();

            // This offer did not round result of partial crossing correctly.
            env(offer(
                alice, btc(5'507'568'706'427'876), jpy(3'472'696'773'391'072)));
            env.close();

            auto const aliceOffers = offersOnAccount(env, alice);
            BEAST_EXPECT(aliceOffers.size() == 1);
            for (auto const& offerPtr : aliceOffers)
            {
                auto const& offer = *offerPtr;
                BEAST_EXPECT(offer[sfLedgerEntryType] == ltOFFER);
                // This test is similar to corresponding Offer_test, except
                // that JPY is scaled by 10**12 and BTC is scaled by 10**17.
                // There is a difference in the expected results.
                // Offer_test expects values
                //  takerGets:2230.682446713524, takerPays: 0.035378
                // MPT test has the same order of magnitude for the scaled
                // values and the first 5 digits match. Is the difference due to
                // int arithmetics?
                BEAST_EXPECT(offer[sfTakerGets] == jpy(2'230'659'191'281'247));
                BEAST_EXPECT(offer[sfTakerPays] == btc(3'537'743'015'958'622));
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testSelfPayXferFeeOffer(FeatureBitset features)
    {
        testcase("Self Pay Xfer Fee");
        // The old offer crossing code does not charge a transfer fee
        // if alice pays alice.  That's different from how payments work.
        // Payments always charge a transfer fee even if the money is staying
        // in the same hands.
        //
        // What's an example where alice pays alice?  There are three actors:
        // gw, alice, and bob.
        //
        //  1. gw issues BTC and USD.  gw charges a 0.2% transfer fee.
        //
        //  2. alice makes an offer to buy XRP and sell USD.
        //  3. bob makes an offer to buy BTC and sell XRP.
        //
        //  4. alice now makes an offer to sell BTC and buy USD.
        //
        // This last offer crosses using auto-bridging.
        //  o alice's last offer sells BTC to...
        //  o bob' offer which takes alice's BTC and sells XRP to...
        //  o alice's first offer which takes bob's XRP and sells USD to...
        //  o alice's last offer.
        //
        // So alice sells USD to herself.
        //
        // There are six cases that we need to test:
        //  o alice crosses her own offer on the first leg (BTC).
        //  o alice crosses her own offer on the second leg (USD).
        //  o alice crosses her own offers on both legs.
        // All three cases need to be tested:
        //  o In reverse (alice has enough BTC to cover her offer) and
        //  o Forward (alice owns less BTC than is in her final offer.
        //
        // It turns out that two of the forward cases fail for a different
        // reason.  They are therefore commented out here, But they are
        // revisited in the testSelfPayUnlimitedFunds() unit test.

        using namespace jtx;
        auto const gw = Account("gw");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base.drops();

            auto const startXrpBalance = XRP(4'000'000);

            env.fund(startXrpBalance, gw);
            env.close();

            auto const btc = issue1(
                {.env = env,
                 .token = "BTC",
                 .issuer = gw,
                 .transferFee = 25'000,});
            using TBtc = std::decay_t<decltype(btc)>;
            env.close();
            auto const usd = issue2(
                {.env = env,
                 .token = "USD",
                 .issuer = gw,
                 .transferFee = 25'000,});
            using TUsd = std::decay_t<decltype(usd)>;
            env.close();

            // Test cases
            struct Actor
            {
                Account acct;
                int offers{};      // offers on account after crossing
                PrettyAmount xrp;  // final expected after crossing
                PrettyAmount btc;  // final expected after crossing
                PrettyAmount usd;  // final expected after crossing
            };
            struct TestData
            {
                // The first three integers give the *index* in actors
                // to assign each of the three roles.  By using indices it is
                // easy for alice to own the offer in the first leg, the second
                // leg, or both.
                std::size_t self{};
                std::size_t leg0{};
                std::size_t leg1{};
                PrettyAmount btcStart;
                std::vector<Actor> actors;
            };

            // clang-format off
            TestData const tests[]{
                //        btcStart   --------------------- actor[0] ---------------------    -------------------- actor[1] -------------------
                {0, 0, 1, btc(200), {{"ann", 0, drops(3900000'000000 - (4 * baseFee)), btc(200), usd(3000)}, {"abe", 0, drops(4100000'000000 - (3 * baseFee)), btc( 0), usd(750)}}},  // no BTC xfer fee
                {0, 1, 0, btc(200), {{"bev", 0, drops(4100000'000000 - (4 * baseFee)), btc( 75), usd(2000)}, {"bob", 0, drops(3900000'000000 - (3 * baseFee)), btc(100), usd(  0)}}},  // no USD xfer fee
                {0, 0, 0, btc(200), {{"cam", 0, drops(4000000'000000 - (5 * baseFee)), btc(200), usd(2000)}                                                     }},  // no xfer fee
                {0, 1, 0, btc( 50), {{"deb", 1, drops(4040000'000000 - (4 * baseFee)), btc(  0), usd(2000)}, {"dan", 1, drops(3960000'000000 - (3 * baseFee)), btc( 40), usd(  0)}}},  // no USD xfer fee
            };
            // clang-format on

            for (auto const& t : tests)
            {
                Account const& self = t.actors[t.self].acct;
                Account const& leg0 = t.actors[t.leg0].acct;
                Account const& leg1 = t.actors[t.leg1].acct;

                for (auto const& actor : t.actors)
                {
                    env.fund(XRP(4'000'000), actor.acct);
                    env.close();

                    if constexpr (std::is_same_v<TBtc, MPT>)
                    {
                        auto mbtc = MPTTester(env, gw, btc);
                        mbtc.authorize({.account = actor.acct});
                    }
                    else
                    {
                        env(trust(actor.acct, btc(400)));
                        env.close();
                    }
                    if constexpr (std::is_same_v<TUsd, MPT>)
                    {
                        auto musd = MPTTester(env, gw, usd);
                        musd.authorize({.account = actor.acct});
                    }
                    else
                    {
                        env(trust(actor.acct, usd(8000)));
                        env.close();
                    }
                    env.close();
                }

                env(pay(gw, self, t.btcStart));
                env(pay(gw, self, usd(2'000)));
                if (self.id() != leg1.id())
                    env(pay(gw, leg1, usd(2'000)));
                env.close();

                // Get the initial offers in place.  Remember their sequences
                // so we can delete them later.
                env(offer(leg0, btc(100), XRP(100'000), tfPassive));
                env.close();
                std::uint32_t const leg0OfferSeq = env.seq(leg0) - 1;

                env(offer(leg1, XRP(100'000), usd(1'000), tfPassive));
                env.close();
                std::uint32_t const leg1OfferSeq = env.seq(leg1) - 1;

                // This is the offer that matters.
                env(offer(self, usd(1'000), btc(100)));
                env.close();
                std::uint32_t const selfOfferSeq = env.seq(self) - 1;

                // Verify results.
                for (auto const& actor : t.actors)
                {
                    // Sometimes Taker crossing gets lazy about deleting offers.
                    // Treat an empty offer as though it is deleted.
                    auto actorOffers = offersOnAccount(env, actor.acct);
                    auto const offerCount = std::distance(
                        actorOffers.begin(),
                        std::ranges::remove_if(actorOffers, [](SLE::const_pointer& offer) {
                            return (*offer)[sfTakerGets].signum() == 0;
                        }).begin());
                    BEAST_EXPECT(offerCount == actor.offers);

                    env.require(Balance(actor.acct, actor.xrp));
                    env.require(Balance(actor.acct, actor.btc));
                    env.require(Balance(actor.acct, actor.usd));
                }
                // Remove any offers that might be left hanging around.  They
                // could bollix up later loops.
                env(offerCancel(leg0, leg0OfferSeq));
                env.close();
                env(offerCancel(leg1, leg1OfferSeq));
                env.close();
                env(offerCancel(self, selfOfferSeq));
                env.close();
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testSelfPayUnlimitedFunds(FeatureBitset features)
    {
        testcase("Self Pay Unlimited Funds");
        // The Taker offer crossing code recognized when Alice was paying
        // Alice the same denomination.  In this case, as long as Alice
        // has a little bit of that denomination, it treats Alice as though
        // she has unlimited funds in that denomination.
        //
        // Huh?  What kind of sense does that make?
        //
        // One way to think about it is to break a single payment into a
        // series of very small payments executed sequentially but very
        // quickly.  Alice needs to pay herself 1 USD, but she only has
        // 0.01 USD.  Alice says, "Hey Alice, let me pay you a penny."
        // Alice does this, taking the penny out of her pocket and then
        // putting it back in her pocket.  Then she says, "Hey Alice,
        // I found another penny.  I can pay you another penny."  Repeat
        // these steps 100 times and Alice has paid herself 1 USD even though
        // she only owns 0.01 USD.
        //
        // That's all very nice, but the payment code does not support this
        // optimization.  In part that's because the payment code can
        // operate on a whole batch of offers.  As a matter of fact, it can
        // deal in two consecutive batches of offers.  It would take a great
        // deal of sorting out to figure out which offers in the two batches
        // had the same owner and give them special processing.  And,
        // honestly, it's a weird little corner case.
        //
        // So, since Flow offer crossing uses the payments engine, Flow
        // offer crossing no longer supports this optimization.
        //
        // The following test shows the difference in the behaviors between
        // Taker offer crossing and Flow offer crossing.

        using namespace jtx;
        auto const gw = Account("gw");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base.drops();

            auto const startXrpBalance = XRP(4'000'000);

            env.fund(startXrpBalance, gw);
            env.close();

            auto const btc = issue1(
                {.env = env, .token = "BTC", .issuer = gw, .limit = 40, .transferFee = 25'000});
            using TBtc = std::decay_t<decltype(btc)>;
            auto const usd = issue2(
                {.env = env, .token = "USD", .issuer = gw, .limit = 8'000, .transferFee = 25'000});
            using TUsd = std::decay_t<decltype(usd)>;
            env.close();

            // Test cases
            struct Actor
            {
                Account acct;
                int offers{};      // offers on account after crossing
                PrettyAmount xrp;  // final expected after crossing
                PrettyAmount btc;  // final expected after crossing
                PrettyAmount usd;  // final expected after crossing
            };
            struct TestData
            {
                // The first three integers give the *index* in actors
                // to assign each of the three roles.  By using indices it is
                // easy for alice to own the offer in the first leg, the second
                // leg, or both.
                std::size_t self{};
                std::size_t leg0{};
                std::size_t leg1{};
                PrettyAmount btcStart;
                std::vector<Actor> actors;
            };

            // clang-format off
            TestData const flowTests[]{
                //         btcStart    ------------------- actor[0] --------------------    ------------------- actor[1] --------------------
                {0, 0, 1, btc(5), {{"gay", 1, drops(3950000'000000 - (4 * baseFee)), btc(5), usd (2500)}, {"gar", 1, drops(4050000'000000 - (3 * baseFee)), btc(0), usd(1375)}}}, // no BTC xfer fee
                {0, 0, 0, btc(5), {{"hye", 2, drops(4000000'000000 - (5 * baseFee)), btc(5), usd (2000)}                                                     }},  // no xfer fee
            };
            // clang-format on

            for (auto const& t : flowTests)
            {
                Account const& self = t.actors[t.self].acct;
                Account const& leg0 = t.actors[t.leg0].acct;
                Account const& leg1 = t.actors[t.leg1].acct;

                for (auto const& actor : t.actors)
                {
                    env.fund(XRP(4'000'000), actor.acct);
                    env.close();

                    if constexpr (std::is_same_v<TBtc, MPT>)
                    {
                        auto mbtc = MPTTester(env, gw, btc);
                        mbtc.authorize({.account = actor.acct});
                    }
                    else
                    {
                        env(trust(actor.acct, btc(40)));
                        env.close();
                    }
                    if constexpr (std::is_same_v<TUsd, MPT>)
                    {
                        auto musd = MPTTester(env, gw, usd);
                        musd.authorize({.account = actor.acct});
                    }
                    else
                    {
                        env(trust(actor.acct, usd(8'000)));
                        env.close();
                    }
                }

                env(pay(gw, self, t.btcStart));
                env(pay(gw, self, usd(2'000)));
                if (self.id() != leg1.id())
                    env(pay(gw, leg1, usd(2'000)));
                env.close();

                // Get the initial offers in place.  Remember their sequences
                // so we can delete them later.
                env(offer(leg0, btc(10), XRP(100'000), tfPassive));
                env.close();
                std::uint32_t const leg0OfferSeq = env.seq(leg0) - 1;

                env(offer(leg1, XRP(100'000), usd(1'000), tfPassive));
                env.close();
                std::uint32_t const leg1OfferSeq = env.seq(leg1) - 1;

                // This is the offer that matters.
                env(offer(self, usd(1'000), btc(10)));
                env.close();
                std::uint32_t const selfOfferSeq = env.seq(self) - 1;

                // Verify results.
                for (auto const& actor : t.actors)
                {
                    // Sometimes Taker offer crossing gets lazy about deleting
                    // offers.  Treat an empty offer as though it is deleted.
                    auto actorOffers = offersOnAccount(env, actor.acct);
                    auto const offerCount = std::distance(
                        actorOffers.begin(),
                        std::ranges::remove_if(actorOffers, [](SLE::const_pointer& offer) {
                            return (*offer)[sfTakerGets].signum() == 0;
                        }).begin());
                    BEAST_EXPECT(offerCount == actor.offers);

                    env.require(Balance(actor.acct, actor.xrp));
                    env.require(Balance(actor.acct, actor.btc));
                    env.require(Balance(actor.acct, actor.usd));
                }
                // Remove any offers that might be left hanging around.  They
                // could bollix up later loops.
                env(offerCancel(leg0, leg0OfferSeq));
                env.close();
                env(offerCancel(leg1, leg1OfferSeq));
                env.close();
                env(offerCancel(self, selfOfferSeq));
                env.close();
            }
        };
        testHelper2TokensMix(test);
    }

    void
    testRequireAuth(FeatureBitset features)
    {
        testcase("lsfRequireAuth");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account("gw");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        env.fund(XRP(400'000), gw, alice, bob);
        env.close();

        // GW requires authorization for holders of its IOUs
        auto gwMUSD =
            MPTTester({.env = env, .issuer = gw, .flags = kMptDexFlags | tfMPTRequireAuth});
        MPT const gwUSD = gwMUSD;

        // Have gw authorize bob and alice
        gwMUSD.authorize({.account = alice});
        gwMUSD.authorize({.account = gw, .holder = alice});
        gwMUSD.authorize({.account = bob});
        gwMUSD.authorize({.account = gw, .holder = bob});
        // Alice is able to place the offer since the GW has authorized her
        env(offer(alice, gwUSD(40), XRP(4'000)));
        env.close();

        env.require(Offers(alice, 1));
        env.require(Balance(alice, gwUSD(0)));

        env(pay(gw, bob, gwUSD(50)));
        env.close();

        env.require(Balance(bob, gwUSD(50)));

        // Bob's offer should cross Alice's
        env(offer(bob, XRP(4'000), gwUSD(40)));
        env.close();

        env.require(Offers(alice, 0));
        env.require(Balance(alice, gwUSD(40)));

        env.require(Offers(bob, 0));
        env.require(Balance(bob, gwUSD(10)));
    }

    void
    testMissingAuth(FeatureBitset features)
    {
        testcase("Missing Auth");
        // 1. gw creates MPTokenIssuance, which requires authorization.
        //    alice creates an offer to acquire USD/gw, an asset for which
        //    she does not own MPToken. This offer fails since alice
        //    doesn't own MPToken and authorization is required.
        //
        // 2. Next, alice creates MPT, but it's not authorized.
        //    alice attempts to create an offer and again fails.
        //
        // 3. Finally, gw authorizes alice to own USD/gw.
        //    At this point alice successfully
        //    creates and crosses an offer for USD/gw.

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account("gw");
        auto const alice = Account("alice");
        auto const bob = Account("bob");

        env.fund(XRP(400'000), gw, alice, bob);
        env.close();

        auto gwMUSD =
            MPTTester({.env = env, .issuer = gw, .flags = kMptDexFlags | tfMPTRequireAuth});
        MPT const gwUSD = gwMUSD;

        // alice can't create an offer because alice doesn't own
        // MPToken and MPTokenIssuance requires authorization
        env(offer(alice, gwUSD(40), XRP(4'000)), Ter(tecNO_AUTH));
        env.close();

        env.require(Offers(alice, 0));
        env.require(Balance(alice, gwUSD(kNone)));

        gwMUSD.authorize({.account = bob});
        gwMUSD.authorize({.account = gw, .holder = bob});

        env(pay(gw, bob, gwUSD(50)));
        env.close();
        env.require(Balance(bob, gwUSD(50)));

        // bob can create an offer since bob owns MPToken
        // and it is authorized.
        env(offer(bob, XRP(4'000), gwUSD(40)));
        env.close();
        std::uint32_t const bobOfferSeq = env.seq(bob) - 1;

        env.require(Offers(alice, 0));

        // alice creates MPToken, which is still not authorized.  alice
        // should still not be able to create an offer for USD/gw.
        gwMUSD.authorize({.account = alice});

        env(offer(alice, gwUSD(40), XRP(4'000)), Ter(tecNO_AUTH));
        env.close();

        env.require(Offers(alice, 0));
        env.require(Balance(alice, gwUSD(0)));

        env.require(Offers(bob, 1));
        env.require(Balance(bob, gwUSD(50)));

        // Delete bob's offer so alice can create an offer without crossing.
        env(offerCancel(bob, bobOfferSeq));
        env.close();
        env.require(Offers(bob, 0));

        // Finally, gw authorizes alice.  Now alice's
        // offer should succeed.
        gwMUSD.authorize({.account = gw, .holder = alice});

        env(offer(alice, gwUSD(40), XRP(4'000)));
        env.close();

        env.require(Offers(alice, 1));

        // Now bob creates his offer again.  alice's offer should cross.
        env(offer(bob, XRP(4'000), gwUSD(40)));
        env.close();

        env.require(Offers(alice, 0));
        env.require(Balance(alice, gwUSD(40)));

        env.require(Offers(bob, 0));
        env.require(Balance(bob, gwUSD(10)));
    }

    void
    testSelfAuth(FeatureBitset features)
    {
        testcase("Self Auth");

        using namespace jtx;

        Env env{*this, features};

        auto const gw = Account("gw");
        auto const alice = Account("alice");

        env.fund(XRP(400'000), gw, alice);
        env.close();

        auto gwMUSD =
            MPTTester({.env = env, .issuer = gw, .flags = kMptDexFlags | tfMPTRequireAuth});
        MPT const gwUSD = gwMUSD;

        // Test that gw can create an offer to buy gw's currency.
        env(offer(gw, gwUSD(40), XRP(4'000)));
        env.close();
        std::uint32_t const gwOfferSeq = env.seq(gw) - 1;
        env.require(Offers(gw, 1));

        // Cancel gw's offer
        env(offerCancel(gw, gwOfferSeq));
        env.close();
        env.require(Offers(gw, 0));

        // Before DepositPreauth an account with lsfRequireAuth set could not
        // create an offer to buy their own currency.  After DepositPreauth
        // they can.
        env(offer(gw, gwUSD(40), XRP(4'000)));
        env.close();

        env.require(Offers(gw, 1));

        // The rest of the test verifies DepositPreauth behavior.

        // Create/authorize alice's MPToken
        gwMUSD.authorize({.account = alice});
        gwMUSD.authorize({.account = gw, .holder = alice});

        env(pay(gw, alice, gwUSD(50)));
        env.close();

        env.require(Balance(alice, gwUSD(50)));

        // alice's offer should cross gw's
        env(offer(alice, XRP(4'000), gwUSD(40)));
        env.close();

        env.require(Offers(alice, 0));
        env.require(Balance(alice, gwUSD(10)));

        env.require(Offers(gw, 0));
    }

    void
    testDeletedOfferIssuer(FeatureBitset features)
    {
        // Show that an offer who's issuer has been deleted cannot be crossed.
        using namespace jtx;

        testcase("Deleted offer issuer");

        auto const mpTokenExists =
            [](jtx::Env const& env, AccountID const& account, MPTID const& issuanceID) -> bool {
            return bool(env.le(keylet::mptoken(issuanceID, account)));
        };

        Account const alice("alice");
        Account const becky("becky");
        Account const carol("carol");
        Account const gw("gateway");

        Env env{*this, features};

        env.fund(XRP(10'000), alice, becky, carol, noripple(gw));

        auto musd = MPTTester({.env = env, .issuer = gw});
        MPT const usd = musd;

        musd.authorize({.account = becky});
        BEAST_EXPECT(mpTokenExists(env, becky, usd.issuanceID));
        env(pay(gw, becky, usd(5)));
        env.close();

        auto mbux = MPTTester({.env = env, .issuer = alice});
        MPT const bux = mbux;

        // Make offers that produce USD and can be crossed two ways:
        // direct XRP -> USD
        // direct BUX -> USD
        env(offer(becky, XRP(2), usd(2)), Txflags(tfPassive));
        std::uint32_t const beckyBuxUsdSeq{env.seq(becky)};
        env(offer(becky, bux(3), usd(3)), Txflags(tfPassive));
        env.close();

        // becky keeps the offers, but removes MPT.
        env(pay(becky, gw, usd(5)));
        musd.authorize({.account = becky, .flags = tfMPTUnauthorize});

        BEAST_EXPECT(!mpTokenExists(env, becky, usd.issuanceID));
        BEAST_EXPECT(isOffer(env, becky, XRP(2), usd(2)));
        BEAST_EXPECT(isOffer(env, becky, bux(3), usd(3)));

        // Have to delete MPTokenIssuance in order to delete
        // the issuer account.
        musd.destroy({});

        // Delete gw's account.
        {
            // The ledger sequence needs to far enough ahead of the account
            // sequence before the account can be deleted.
            int const delta = [&env, &gw, openLedgerSeq = env.current()->seq()] -> int {
                std::uint32_t const gwSeq{env.seq(gw)};
                if (gwSeq + 255 > openLedgerSeq)
                    return gwSeq - openLedgerSeq + 255;
                return 0;
            }();

            for (int i = 0; i < delta; ++i)
                env.close();

            // Account deletion has a high fee.  Account for that.
            env(acctdelete(gw, alice), Fee(drops(env.current()->fees().increment)));
            env.close();

            // Verify that gw's account root is gone from the ledger.
            BEAST_EXPECT(!env.closed()->exists(keylet::account(gw.id())));
        }

        // alice crosses becky's first offer.  The offer create fails because
        // the USD issuer is not in the ledger.
        env(offer(alice, usd(2), XRP(2)), Ter(tecNO_ISSUER));
        env.close();
        env.require(Offers(alice, 0));
        BEAST_EXPECT(isOffer(env, becky, XRP(2), usd(2)));
        BEAST_EXPECT(isOffer(env, becky, bux(3), usd(3)));

        // alice crosses becky's second offer.  Again, the offer create fails
        // because the USD issuer is not in the ledger.
        env(offer(alice, usd(3), bux(3)), Ter(tecNO_ISSUER));
        env.require(Offers(alice, 0));
        BEAST_EXPECT(isOffer(env, becky, XRP(2), usd(2)));
        BEAST_EXPECT(isOffer(env, becky, bux(3), usd(3)));

        // Cancel becky's BUX -> USD offer so we can try auto-bridging.
        env(offerCancel(becky, beckyBuxUsdSeq));
        env.close();
        BEAST_EXPECT(!isOffer(env, becky, bux(3), usd(3)));

        // alice creates an offer that can be auto-bridged with becky's
        // remaining offer.
        mbux.authorize({.account = carol});
        env(pay(alice, carol, bux(2)));

        env(offer(alice, bux(2), XRP(2)));
        env.close();

        // carol attempts the auto-bridge.  Again, the offer create fails
        // because the USD issuer is not in the ledger.
        env(offer(carol, usd(2), bux(2)), Ter(tecNO_ISSUER));
        env.close();
        BEAST_EXPECT(isOffer(env, alice, bux(2), XRP(2)));
        BEAST_EXPECT(isOffer(env, becky, XRP(2), usd(2)));
    }

    // Helper function that returns offers on an account sorted by sequence.
    static std::vector<SLE::const_pointer>
    sortedOffersOnAccount(jtx::Env& env, jtx::Account const& acct)
    {
        std::vector<SLE::const_pointer> offers{offersOnAccount(env, acct)};
        std::ranges::sort(offers, [](SLE::ConstRef rhs, SLE::ConstRef lhs) {
            return (*rhs)[sfSequence] < (*lhs)[sfSequence];
        });
        return offers;
    }

    void
    testTicketOffer(FeatureBitset features)
    {
        testcase("Ticket Offers");

        using namespace jtx;

        // Two goals for this test.
        //
        //  o Verify that offers can be created using tickets.
        //
        //  o Show that offers in the _same_ order book remain in
        //    chronological order regardless of sequence/ticket numbers.
        Env env{*this, features};
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};

        env.fund(XRP(10'000), gw, alice, bob);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice, bob}});

        env(pay(gw, alice, usd(200)));
        env.close();

        // Create four offers from the same account with identical quality
        // so they go in the same order book.  Each offer goes in a different
        // ledger so the chronology is clear.
        std::uint32_t const offerId0{env.seq(alice)};
        env(offer(alice, XRP(50), usd(50)));
        env.close();

        // Create two tickets.
        std::uint32_t const ticketSeq{env.seq(alice) + 1};
        env(ticket::create(alice, 2));
        env.close();

        // Create another sequence-based offer.
        std::uint32_t const offerId1{env.seq(alice)};
        BEAST_EXPECT(offerId1 == offerId0 + 4);
        env(offer(alice, XRP(50), usd(50)));
        env.close();

        // Create two ticket based offers in reverse order.
        std::uint32_t const offerId2{ticketSeq + 1};
        env(offer(alice, XRP(50), usd(50)), ticket::Use(offerId2));
        env.close();

        // Create the last offer.
        std::uint32_t const offerId3{ticketSeq};
        env(offer(alice, XRP(50), usd(50)), ticket::Use(offerId3));
        env.close();

        // Verify that all of alice's offers are present.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 4);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerId0);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerId3);
            BEAST_EXPECT(offers[2]->getFieldU32(sfSequence) == offerId2);
            BEAST_EXPECT(offers[3]->getFieldU32(sfSequence) == offerId1);
            env.require(Balance(alice, usd(200)));
            env.require(Owners(alice, 5));
        }

        // Cross alice's first offer.
        env(offer(bob, usd(50), XRP(50)));
        env.close();

        // Verify that the first offer alice created was consumed.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 3);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerId3);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerId2);
            BEAST_EXPECT(offers[2]->getFieldU32(sfSequence) == offerId1);
        }

        // Cross alice's second offer.
        env(offer(bob, usd(50), XRP(50)));
        env.close();

        // Verify that the second offer alice created was consumed.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 2);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerId3);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerId2);
        }

        // Cross alice's third offer.
        env(offer(bob, usd(50), XRP(50)));
        env.close();

        // Verify that the third offer alice created was consumed.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 1);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerId3);
        }

        // Cross alice's last offer.
        env(offer(bob, usd(50), XRP(50)));
        env.close();

        // Verify that the third offer alice created was consumed.
        {
            auto const offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.empty());
        }
        env.require(Balance(alice, usd(0)));
        env.require(Owners(alice, 1));
        env.require(Balance(bob, usd(200)));
        env.require(Owners(bob, 1));
    }

    void
    testTicketCancelOffer(FeatureBitset features)
    {
        testcase("Ticket Cancel Offers");

        using namespace jtx;

        // Verify that offers created with or without tickets can be canceled
        // by transactions with or without tickets.
        Env env{*this, features};
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};

        env.fund(XRP(10'000), gw, alice);
        env.close();

        MPT const usd = MPTTester({.env = env, .issuer = gw, .holders = {alice}});

        env.require(Owners(alice, 1), Tickets(alice, 0));

        env(pay(gw, alice, usd(200)));
        env.close();

        // Create the first of four offers using a sequence.
        std::uint32_t const offerSeqId0{env.seq(alice)};
        env(offer(alice, XRP(50), usd(50)));
        env.close();
        env.require(Owners(alice, 2), Tickets(alice, 0));

        // Create four tickets.
        std::uint32_t const ticketSeq{env.seq(alice) + 1};
        env(ticket::create(alice, 4));
        env.close();
        env.require(Owners(alice, 6), Tickets(alice, 4));

        // Create the second (also sequence-based) offer.
        std::uint32_t const offerSeqId1{env.seq(alice)};
        BEAST_EXPECT(offerSeqId1 == offerSeqId0 + 6);
        env(offer(alice, XRP(50), usd(50)));
        env.close();

        // Create the third (ticket-based) offer.
        std::uint32_t const offerTixId0{ticketSeq + 1};
        env(offer(alice, XRP(50), usd(50)), ticket::Use(offerTixId0));
        env.close();

        // Create the last offer.
        std::uint32_t const offerTixId1{ticketSeq};
        env(offer(alice, XRP(50), usd(50)), ticket::Use(offerTixId1));
        env.close();

        // Verify that all of alice's offers are present.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 4);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerSeqId0);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerTixId1);
            BEAST_EXPECT(offers[2]->getFieldU32(sfSequence) == offerTixId0);
            BEAST_EXPECT(offers[3]->getFieldU32(sfSequence) == offerSeqId1);
            env.require(Balance(alice, usd(200)));
            env.require(Owners(alice, 7));
        }

        // Use a ticket to cancel an offer created with a sequence.
        env(offerCancel(alice, offerSeqId0), ticket::Use(ticketSeq + 2));
        env.close();

        // Verify that offerSeqId_0 was canceled.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 3);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerTixId1);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerTixId0);
            BEAST_EXPECT(offers[2]->getFieldU32(sfSequence) == offerSeqId1);
        }

        // Use a ticket to cancel an offer created with a ticket.
        env(offerCancel(alice, offerTixId0), ticket::Use(ticketSeq + 3));
        env.close();

        // Verify that offerTixId_0 was canceled.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 2);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerTixId1);
            BEAST_EXPECT(offers[1]->getFieldU32(sfSequence) == offerSeqId1);
        }

        // All of alice's tickets should now be used up.
        env.require(Owners(alice, 3), Tickets(alice, 0));

        // Use a sequence to cancel an offer created with a ticket.
        env(offerCancel(alice, offerTixId1));
        env.close();

        // Verify that offerTixId_1 was canceled.
        {
            auto offers = sortedOffersOnAccount(env, alice);
            BEAST_EXPECT(offers.size() == 1);
            BEAST_EXPECT(offers[0]->getFieldU32(sfSequence) == offerSeqId1);
        }

        // Use a sequence to cancel an offer created with a sequence.
        env(offerCancel(alice, offerSeqId1));
        env.close();

        // Verify that offerSeqId_1 was canceled.
        // All of alice's tickets should now be used up.
        env.require(Owners(alice, 1), Tickets(alice, 0), Offers(alice, 0));
    }

    void
    testFillOrKill(FeatureBitset features)
    {
        testcase("fixFillOrKill");
        using namespace jtx;
        Account const issuer("issuer");
        Account const maker("maker");
        Account const taker("taker");

        auto const test = [&](auto&& issue1, auto&& issue2) {
            Env env(*this, features);

            env.fund(XRP(1'000), issuer);
            env.fund(XRP(1'000), maker, taker);
            env.close();

            auto const usd =
                issue1({.env = env, .token = "USD", .issuer = issuer, .holders = {maker, taker}});
            auto const eur =
                issue2({.env = env, .token = "EUR", .issuer = issuer, .holders = {maker, taker}});

            env(pay(issuer, maker, usd(1'000)));
            env(pay(issuer, taker, usd(1'000)));
            env(pay(issuer, maker, eur(1'000)));
            env.close();

            auto makerUSDBalance = env.balance(maker, usd).value();
            auto takerUSDBalance = env.balance(taker, usd).value();
            auto makerEURBalance = env.balance(maker, eur).value();
            auto takerEURBalance = env.balance(taker, eur).value();
            auto makerXRPBalance = env.balance(maker, XRP).value();
            auto takerXRPBalance = env.balance(taker, XRP).value();

            // tfFillOrKill, TakerPays must be filled
            {
                TER const err = features[fixFillOrKill] ? TER(tesSUCCESS) : tecKILLED;

                env(offer(maker, XRP(100), usd(100)));
                env.close();

                env(offer(taker, usd(100), XRP(101)), Txflags(tfFillOrKill), Ter(err));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                if (err == tesSUCCESS)
                {
                    makerUSDBalance -= usd(100);
                    takerUSDBalance += usd(100);
                    makerXRPBalance += XRP(100).value();
                    takerXRPBalance -= XRP(100).value();
                }
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(100), XRP(100)));
                env.close();

                env(offer(taker, XRP(100), usd(101)), Txflags(tfFillOrKill), Ter(err));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                if (err == tesSUCCESS)
                {
                    makerUSDBalance += usd(100);
                    takerUSDBalance -= usd(100);
                    makerXRPBalance -= XRP(100).value();
                    takerXRPBalance += XRP(100).value();
                }
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(100), eur(100)));
                env.close();

                env(offer(taker, eur(100), usd(101)), Txflags(tfFillOrKill), Ter(err));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                if (err == tesSUCCESS)
                {
                    makerUSDBalance += usd(100);
                    takerUSDBalance -= usd(100);
                    makerEURBalance -= eur(100);
                    takerEURBalance += eur(100);
                }
                BEAST_EXPECT(expectOffers(env, taker, 0));
            }

            // tfFillOrKill + tfSell, TakerGets must be filled
            {
                env(offer(maker, XRP(101), usd(101)));
                env.close();

                env(offer(taker, usd(100), XRP(101)), Txflags(tfFillOrKill | tfSell));
                env.close();

                makerUSDBalance -= usd(101);
                takerUSDBalance += usd(101);
                makerXRPBalance += XRP(101).value() - txFee(env, 1);
                takerXRPBalance -= XRP(101).value() + txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(101), XRP(101)));
                env.close();

                env(offer(taker, XRP(100), usd(101)), Txflags(tfFillOrKill | tfSell));
                env.close();

                makerUSDBalance += usd(101);
                takerUSDBalance -= usd(101);
                makerXRPBalance -= XRP(101).value() + txFee(env, 1);
                takerXRPBalance += XRP(101).value() - txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(101), eur(101)));
                env.close();

                env(offer(taker, eur(100), usd(101)), Txflags(tfFillOrKill | tfSell));
                env.close();

                makerUSDBalance += usd(101);
                takerUSDBalance -= usd(101);
                makerEURBalance -= eur(101);
                takerEURBalance += eur(101);
                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));
            }

            // Fail regardless of fixFillOrKill amendment
            for (auto const flags : {tfFillOrKill, tfFillOrKill + tfSell})
            {
                env(offer(maker, XRP(100), usd(100)));
                env.close();

                env(offer(taker, usd(100), XRP(99)), Txflags(flags), Ter(tecKILLED));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(100), XRP(100)));
                env.close();

                env(offer(taker, XRP(100), usd(99)), Txflags(flags), Ter(tecKILLED));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));

                env(offer(maker, usd(100), eur(100)));
                env.close();

                env(offer(taker, eur(100), usd(99)), Txflags(flags), Ter(tecKILLED));
                env.close();

                makerXRPBalance -= txFee(env, 1);
                takerXRPBalance -= txFee(env, 1);
                BEAST_EXPECT(expectOffers(env, taker, 0));
            }

            BEAST_EXPECT(
                env.balance(maker, usd) == makerUSDBalance &&
                env.balance(taker, usd) == takerUSDBalance &&
                env.balance(maker, eur) == makerEURBalance &&
                env.balance(taker, eur) == takerEURBalance &&
                env.balance(maker, XRP) == makerXRPBalance &&
                env.balance(taker, XRP) == takerXRPBalance);
        };
        testHelper2TokensMix(test);
    }

    void
    testTickSize(FeatureBitset features)
    {
        testcase("Tick Size");

        using namespace jtx;

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};

        auto const getIOU = [&](Env& env) -> PrettyAsset {
            static int kI = 0;
            std::string const name = "IO" + std::to_string(kI++);
            auto const iou = gw[name];
            env(trust(alice, iou(1'000)));
            env(pay(gw, alice, iou(100)));
            env.close();
            return iou;
        };
        auto const getMPT = [&](Env& env) -> PrettyAsset {
            MPT const mpt =
                MPTTester({.env = env, .issuer = gw, .holders = {alice}, .pay = 1'000'000'000});
            return mpt;
        };
        auto const getXRP = [&](Env& env) -> PrettyAsset { return XRP; };

        using ToAsset = std::function<PrettyAsset(Env&)>;
        struct TestInfo
        {
            ToAsset toAsset1;
            ToAsset toAsset2;
            int val1;
            int val2;
        };
        // XRP/MPT, MPT/XRP, MPT/MPT offers are not adjusted for TickSize
        // IOU/IOU, XRP/IOU, IOU/XRP offers have TickSize logic unchanged
        // IOU/MPT, MPT/IOU have TickSize logic applied to adjust IOU only
        std::vector<TestInfo> const tests = {
            {.toAsset1 = getIOU, .toAsset2 = getIOU, .val1 = 10, .val2 = 30},
            {.toAsset1 = getIOU, .toAsset2 = getXRP, .val1 = 10, .val2 = 30'000'000},
            {.toAsset1 = getXRP, .toAsset2 = getIOU, .val1 = 10'000'000, .val2 = 30},
            {.toAsset1 = getMPT, .toAsset2 = getXRP, .val1 = 10'000'000, .val2 = 30'000'000},
            {.toAsset1 = getXRP, .toAsset2 = getMPT, .val1 = 10'000'000, .val2 = 30'000'000},
            {.toAsset1 = getIOU, .toAsset2 = getMPT, .val1 = 10, .val2 = 30'000'000},
            {.toAsset1 = getMPT, .toAsset2 = getIOU, .val1 = 10'000'000, .val2 = 30},
            {.toAsset1 = getMPT, .toAsset2 = getMPT, .val1 = 10'000'000, .val2 = 30'000'000},
        };
        for (TestInfo const& t : tests)
        {
            Env env{*this, features};
            env.fund(XRP(10'000), gw, alice);
            env.close();

            auto const xts = t.toAsset1(env);
            auto const xxx = t.toAsset2(env);

            auto const tokenType = [](PrettyAsset const& asset) -> std::string {
                return asset.raw().visit(
                    [&](Issue const& issue) { return issue.native() ? "XRPIssue" : "Issue"; },
                    [&](MPTIssue const&) { return "MPTIssue"; });
            };

            testcase << "offer: " << tokenType(xts) << "/" << tokenType(xxx);

            {
                // Gateway sets its tick size to 5
                auto txn = noop(gw);
                txn[sfTickSize.fieldName] = 5;
                env(txn);
                BEAST_EXPECT((*env.le(gw))[sfTickSize] == 5);
            }

            env(offer(alice, xts(t.val1), xxx(t.val2)));
            env(offer(alice, xts(t.val2), xxx(t.val1)));
            env(offer(alice, xts(t.val1), xxx(t.val2)), Json(jss::Flags, tfSell));
            env(offer(alice, xts(t.val2), xxx(t.val1)), Json(jss::Flags, tfSell));

            std::map<std::uint32_t, std::pair<STAmount, STAmount>> offers;
            forEachItem(*env.current(), alice, [&](SLE::ConstRef sle) {
                if (sle->getType() == ltOFFER)
                {
                    offers.emplace(
                        (*sle)[sfSequence],
                        std::make_pair((*sle)[sfTakerPays], (*sle)[sfTakerGets]));
                }
            });

            // first offer
            auto it = offers.begin();
            BEAST_EXPECT(it != offers.end());
            if (xxx.native() && !xts.holds<MPTIssue>())
            {
                BEAST_EXPECT(
                    it->second.first == xts(t.val1) && it->second.second == XRPAmount(29'999'400));
            }
            else if (!xxx.integral())
            {
                BEAST_EXPECT(
                    it->second.first == xts(t.val1) && it->second.second < xxx(t.val2) &&
                    it->second.second > STAmount(xxx, 29'9994, -4));
            }
            else
            {
                BEAST_EXPECT(it->second.first == xts(t.val1) && it->second.second == xxx(t.val2));
            }

            // second offer
            ++it;
            BEAST_EXPECT(it != offers.end());
            BEAST_EXPECT(it->second.first == xts(t.val2) && it->second.second == xxx(t.val1));

            // third offer
            ++it;
            BEAST_EXPECT(it != offers.end());
            if (xts.native() && !xxx.holds<MPTIssue>())
            {
                BEAST_EXPECT(
                    it->second.first == XRPAmount(10'000'200) && it->second.second == xxx(t.val2));
            }
            else if (!xts.integral())
            {
                BEAST_EXPECT(
                    it->second.first == STAmount(xts, 10'0002, -4) &&
                    it->second.second == xxx(t.val2));
            }
            else
            {
                BEAST_EXPECT(it->second.first == xts(t.val1) && it->second.second == xxx(t.val2));
            }

            // fourth offer
            // exact TakerPays is XTS(1/.033333)
            ++it;
            BEAST_EXPECT(it != offers.end());
            BEAST_EXPECT(it->second.first == xts(t.val2) && it->second.second == xxx(t.val1));

            BEAST_EXPECT(++it == offers.end());
        }
    }

    void
    testMPTOfferZeroRate(FeatureBitset features)
    {
        // An MPT offer whose quality is not representable must not REST -- on
        // both the buy and sell sides, with or without a TickSize on the IOU
        // issuer. Here nothing crosses it, so the whole offer is the remainder
        // and the result is tecKILLED with nothing placed.
        //
        // getRate(TakerGets, TakerPays) returns 0 when the rate overflows: a
        // large MPT TakerPays (XLS-0082 allows up to 2^63-1) over a small IOU
        // TakerGets. Such an offer would otherwise (a) rest in the quality-0
        // book directory, whose index equals getBookBase(), which BookTip's
        // strict successor scan never returns -- so it can never be crossed yet
        // still consumes the owner's reserve; and (b) on a TickSize market,
        // drive the tick-rounding path in applyGuts to divide by a zero rate,
        // throwing and surfacing as tefEXCEPTION. A normally-priced offer in the
        // same market is unaffected.
        //
        // Under MPTokensV2 divide() keeps a large MPT quotient in range, so a
        // large MPT is only unrepresentable against a tiny IOU: its rate is
        // then beyond the IOU exponent range. The inverse underflows, so no
        // counterparty offer can rest either, and nothing crosses.
        testcase("MPT Offer Zero Rate");

        using namespace jtx;

        auto const kBigMpt = 5'000'000'000'000'000'000LL;

        auto const runScenario = [&](bool withTickSize) {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const alice = Account{"alice"};
            env.fund(XRP(10'000), gw, alice);
            env.close();

            auto const usd = gw["USD"];
            env(trust(alice, usd(1'000)));
            env(pay(gw, alice, usd(100)));
            env.close();

            // The smallest IOU amount, 1e-81. kBigMpt over it is ~5e99.
            STAmount const tiny{usd.issue(), STAmount::kMinValue, STAmount::kMinOffset};

            if (withTickSize)
            {
                auto txn = noop(gw);
                txn[sfTickSize.fieldName] = 5;
                env(txn);
                env.close();
                BEAST_EXPECT((*env.le(gw))[sfTickSize] == 5);
            }

            // gw issues a DEX-tradable MPT (CanTrade | CanTransfer by default)
            // and authorizes alice to hold it.
            MPT const mpt = MPTTester(
                {.env = env, .issuer = gw, .holders = {alice}, .maxAmt = kMaxMpTokenAmount});

            // Buy side: TakerPays = large MPT, TakerGets = the smallest IOU.
            // getRate() overflows to 0 and nothing crosses -> killed, no
            // offer placed and no reserve consumed.
            BEAST_EXPECT(getRate(tiny, mpt(kBigMpt)) == 0);
            env(offer(alice, mpt(kBigMpt), tiny), Ter(tecKILLED));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).empty());

            // Sell side (tfSell): killed regardless of the flag, since the
            // rate is computed from the raw amounts either way.
            env(offer(alice, mpt(kBigMpt), tiny, tfSell), Ter(tecKILLED));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).empty());

            // The same MPT against 1 USD used to be unrepresentable too
            // (quotient above 2^64); it now rests at its true quality.
            BEAST_EXPECT(
                amountFromQuality(getRate(usd(1), mpt(kBigMpt))) ==
                STAmount(noIssue(), Number{mpt(kBigMpt).value()} / Number{usd(1).value()}));
            env(offer(alice, mpt(kBigMpt), usd(1)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).size() == 1);

            // Control: a normally-priced offer in the same market still
            // places (and the tick-size rounding path still works when
            // withTickSize is set).
            env(offer(alice, mpt(10'000'000), usd(30)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).size() == 2);
        };

        // Without a TickSize: previously placed as a dead, never-crossable
        // quality-0 entry that still consumed reserve.
        runScenario(/*withTickSize=*/false);
        // With a TickSize: previously threw and surfaced as tefEXCEPTION. The
        // rounding is now skipped when the rate is unrepresentable.
        runScenario(/*withTickSize=*/true);
    }

    void
    testZeroRateXrpIouOffer(FeatureBitset features)
    {
        // A rate-0 offer is reachable without MPT: for XRP/IOU the "too
        // good" underflow path makes getRate() return 0 when a tiny IOU
        // TakerPays is divided by an XRP TakerGets.
        //
        // Without featureMPTokensV2 the offer is accepted and placed, but
        // rests in the quality-0 book directory (whose index == getBookBase),
        // which BookTip's strict successor scan never returns -- so it can
        // never be crossed, even by a willing, better-priced counterparty.
        // With featureMPTokensV2 the same offer crosses nothing and is not
        // placed, so it is killed.
        testcase("Zero Rate XRP/IOU Offer");

        using namespace jtx;

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        auto const usd = gw["USD"];

        // Smallest-magnitude IOU: mantissa kMinValue, exponent kMinOffset
        // (= 1e-81). divide(tinyUsd, XRP(1000)) underflows below kMinOffset
        // and canonicalizes to 0, so getRate() returns 0.
        auto const tinyUsd = STAmount{usd, UINT64_C(1'000'000'000'000'000), -96};

        auto const setup = [&](Env& env) {
            env.fund(XRP(100'000), gw, alice, bob);
            env.close();
            env(trust(alice, usd(1'000)));
            env(trust(bob, usd(1'000)));
            env(pay(gw, bob, usd(100)));
            env.close();
        };

        // featureMPTokensV2 disabled: legacy behavior -- placed but inert.
        {
            Env env{*this, features - featureMPTokensV2};
            setup(env);

            // TakerPays = tiny IOU, TakerGets = XRP -> rate 0.
            BEAST_EXPECT(getRate(XRP(1'000), tinyUsd) == 0);
            env(offer(alice, tinyUsd, XRP(1'000)), Ter(tesSUCCESS));
            env.close();

            auto const aliceOffers = offersOnAccount(env, alice);
            BEAST_EXPECT(aliceOffers.size() == 1);
            // Placed in the quality-0 book directory.
            BEAST_EXPECT(getQuality((*aliceOffers.front())[sfBookDirectory]) == 0);

            // A complementary offer that would cross a usable offer at this
            // (astronomically good) price does NOT cross it, because the
            // quality-0 directory is never visited: both offers rest.
            env(offer(bob, XRP(1'000), usd(10)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).size() == 1);
            BEAST_EXPECT(offersOnAccount(env, bob).size() == 1);
        }

        // featureMPTokensV2 disabled, with a TickSize on the IOU issuer: the
        // tick-rounding path divides by the zero rate and throws, surfacing as
        // tefEXCEPTION. Legacy behavior, and it must stay that way -- the
        // guard that skips the rounding is gated on the amendment, since
        // changing this without a gate would fork a pre-amendment ledger.
        {
            Env env{*this, features - featureMPTokensV2};
            setup(env);

            auto txn = noop(gw);
            txn[sfTickSize.fieldName] = 5;
            env(txn);
            env.close();
            BEAST_EXPECT((*env.le(gw))[sfTickSize] == 5);

            BEAST_EXPECT(getRate(XRP(1'000), tinyUsd) == 0);
            env(offer(alice, tinyUsd, XRP(1'000)), Ter(tefEXCEPTION));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).empty());
        }

        // featureMPTokensV2 enabled: nothing crosses, so the remainder is the
        // whole offer and it is killed rather than placed.
        {
            Env env{*this, features};
            setup(env);

            BEAST_EXPECT(getRate(XRP(1000), tinyUsd) == 0);
            env(offer(alice, tinyUsd, XRP(1000)), Ter(tecKILLED));
            env.close();
            BEAST_EXPECT(offersOnAccount(env, alice).empty());
        }

        // featureMPTokensV2 enabled, with a counterparty already on the book:
        // the same unrepresentable quality now CROSSES. This is the reviewer's
        // objection with no MPT anywhere in it -- the old preflight check
        // rejected this outright even though it fills completely and rests
        // nothing.
        {
            Env env{*this, features};
            setup(env);

            // Bob rests first: he gives usd(10) to receive XRP(1'000).
            auto const bobSeq = env.seq(bob);
            env(offer(bob, XRP(1'000), usd(10)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);

            // Alice offers up to XRP(1'000) for a dust amount of USD -- rate
            // 0, at a price bob's offer improves on enormously.
            BEAST_EXPECT(getRate(XRP(1'000), tinyUsd) == 0);
            env(offer(alice, tinyUsd, XRP(1'000)), Ter(tesSUCCESS));
            env.close();

            // Alice asked for dust and got exactly that, so her offer is
            // fully satisfied and never reaches the book. Bob's offer is
            // barely touched and stays. The old preflight check rejected this
            // transaction outright, with no MPT involved anywhere.
            BEAST_EXPECT(env.balance(alice, usd).value() == tinyUsd);
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);
            BEAST_EXPECT(offersOnAccount(env, alice).empty());
        }
    }

    void
    testAutoCreateReserve(FeatureBitset features)
    {
        // When an offer on the book is partially crossed, the payment engine
        // auto-creates a new ledger object (MPToken or IOU trustline) for the
        // offer owner to hold the incoming asset.  This happens inside
        // BookStep::forEachOffer (MPT: checkCreateMPT) and BookStep::consumeOffer
        // (IOU: directSendNoFeeIOU -> trustCreate) without a reserve sufficiency
        // check.  The offer owner can therefore end up with more objects than
        // their XRP balance can reserve for, consistent with IOU behavior.

        testcase("Auto-Create Object Without Reserve Check During Partial Crossing");

        using namespace jtx;

        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const carol = Account{"carol"};
        auto const bob = Account{"bob"};

        auto const test = [&](auto&& getToken, auto&& execTx) {
            // MPT/IOU: carol's existing offer buys MPT/IOU by selling XRP.
            // carol has no MPToken/Trustline for this issuance.  When alice partially crosses
            // carol's offer, an MPToken/Trustline is auto-created for carol without checking
            // that she can afford the extra reserve slot.
            Env env{*this, features};

            auto const f = env.current()->fees().base;
            auto const r = reserve(env, 0);
            auto const inc = reserve(env, 1) - r;

            env.fund(XRP(10'000), gw, alice, bob);

            // getToken:
            //  - Create MPT with CanTransfer + CanTrade; authorize alice as holder.
            //  - Create IOU trustline
            auto const token = getToken(env);

            // carol: reserve(0) + 1 increment + fee covers placing one offer.
            // After the offer tx she has exactly reserve(1) + XRP(30).
            // XRP(30) < inc (50 XRP), so receiving a second object will put her
            // below reserve(2).
            if (BEAST_EXPECT(inc > XRP(30)))
                env.fund(r + inc + f + XRP(30), carol);

            // carol's offer goes on the book (no counterpart yet).
            // TakerPays=Token(30): carol will receive Token when crossed.
            // TakerGets=XRP(30):  carol will give XRP when crossed.
            env(offer(carol, token(30), XRP(30)));
            env.require(Owners(carol, 1));

            // Execute offer create or cross-currency payment
            // alice partially crosses carol's offer.
            // alice sends Token(15) to carol and receives XRP(15).
            // Token:
            // - MPT: checkCreateMPT auto-creates an MPToken for carol (no reserve check).
            // - IOU: directSendNoFeeIOU auto-creates an Trustline for carol (no reserve check).
            execTx(env, token);

            // Carol now owns 2 objects (remaining offer + new MPToken) even
            // though her XRP balance is only reserve(1) + XRP(15), which is
            // below reserve(2) = reserve(1) + inc.
            auto const carolBalance = r + inc + XRP(15);
            env.require(Owners(carol, 2), Balance(carol, token(15)), Balance(carol, carolBalance));
            BEAST_EXPECT(carolBalance < r + 2 * inc);  // below reserve(2)
        };
        std::function<PrettyAsset(Env&)> const getIOU = [&](Env& env) -> PrettyAsset {
            env.trust(gw["USD"](1'000), alice);
            env(pay(gw, alice, gw["USD"](100)));
            return gw["USD"];
        };
        std::function<PrettyAsset(Env&)> const getMPT = [&](Env& env) -> PrettyAsset {
            MPT const mpT1 = MPTTester({.env = env, .issuer = gw, .holders = {alice}, .pay = 100});
            return mpT1;
        };
        for (auto&& getToken : {getIOU, getMPT})
        {
            test(getToken, [&](Env& env, PrettyAsset const& token) {
                // alice partially crosses carol's offer.
                // alice sends Token(15) to carol and receives XRP(15).
                // Token is MPT: checkCreateMPT auto-creates an MPToken for carol (no reserve
                // check). Token is IOU: directSendNoFeeIOU auto-creates a trustline for carol (no
                // reserve check).
                env(offer(alice, XRP(15), token(15)));
            });
            test(getToken, [&](Env& env, PrettyAsset const& token) {
                // Similar to above but with cross-currency payment.
                env(pay(alice, bob, XRP(15)),
                    Sendmax(token(15)),
                    Path(~XRP),
                    Txflags(tfNoRippleDirect | tfPartialPayment));
            });
        }
    }

    void
    testMPTOfferLargeRemainderCross(FeatureBitset features)
    {
        // A bid for a large MPT amount paid in IOU partially crosses a small
        // ask. flowCross then recomputes the remainder with
        // mulRound(afterCross.out [MPT], rate, IOU): an MPT operand with a
        // non-MPT result. That took the legacy 16-digit path and overflowed
        // once TakerPays * rateMantissa exceeded ~1.8e33, failing the
        // transaction with tecINTERNAL (fee charged, cross rolled back,
        // nothing placed). Any MPT operand now uses Number arithmetic, so the
        // cross settles.
        testcase("MPT Offer large remainder after partial cross");

        using namespace jtx;

        // alice bids `pays` MPT for `gets` USD; bob asks 1,000 MPT at the same
        // price. Alice's remainder rests with TakerGets `remainderGets`.
        auto const test = [&](std::int64_t pays,
                              std::int64_t gets,
                              std::int64_t askGets,
                              std::int64_t remainderGets) {
            Env env{*this, features};
            Account const gw{"gw"};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            auto const usd = gw["USD"];
            env(trust(alice, usd(2 * gets)));
            env(trust(bob, usd(2 * gets)));
            env(pay(gw, alice, usd(2 * gets)));

            MPT const mpt = MPTTester(
                {.env = env, .issuer = gw, .holders = {alice, bob}, .maxAmt = kMaxMpTokenAmount});
            env(pay(gw, bob, mpt(1'000)));
            auto const askSeq = env.seq(bob);
            env(offer(bob, usd(askGets), mpt(1'000)));
            env.close();

            auto const bidSeq = env.seq(alice);
            env(offer(alice, mpt(pays), usd(gets)));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == mpt(1'000));
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(0));
            BEAST_EXPECT(env.balance(bob, usd) == usd(askGets));
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(askSeq))) == nullptr);
            auto const bid = env.le(keylet::offer(alice.id(), SeqProxy::rawSequence(bidSeq)));
            if (BEAST_EXPECT(bid))
            {
                BEAST_EXPECT((*bid)[sfTakerPays] == mpt(pays - 1'000));
                BEAST_EXPECT((*bid)[sfTakerGets] == usd(remainderGets));
            }
        };

        // 1e18 MPT at 9e-3 USD per unit: the remainder's mulRound overflowed
        // the legacy path (1e18 * 9e15 > 1.8e33) but its rate is
        // representable, so it rests at the exact 9e-3.
        test(1'000'000'000'000'000'000LL, 9'000'000'000'000'000LL, 9, 8'999'999'999'999'991LL);
        // 5e18 MPT at 1e-3 USD per unit: the remainder's quotient in divide()
        // is above 2^64. It used to make getRate() return 0 and the remainder
        // was not placed; it now rests.
        test(5'000'000'000'000'000'000LL, 5'000'000'000'000'000LL, 1, 4'999'999'999'999'999LL);
    }

    void
    testPartiallyFundedLargeMPTAsk(FeatureBitset features)
    {
        // carol sells 5e17 MPT for 1,000 USD but holds only 4.8e17 MPT.
        // BookStep reduces the offer by her funds with
        // mulRoundStrict(funds [MPT], rate, USD): an MPT operand with an IOU
        // result. On the legacy 16-digit path the product (9.6e18) fit in
        // uint64 but not int64 and wrapped to a negative USD amount without
        // throwing. Sending it failed, the strand went dry, and the offer was
        // never removed, so every crossing or payment through the book failed.
        // Any MPT operand now uses Number arithmetic and the offer is taken.
        testcase("Partially funded large MPT ask");

        using namespace jtx;

        for (bool const payment : {false, true})
        {
            Env env{*this, features};
            Account const gw{"gw"};
            Account const bob{"bob"};
            Account const carol{"carol"};
            Account const dan{"dan"};
            env.fund(XRP(10'000), gw, bob, carol, dan);
            env.close();

            auto const usd = gw["USD"];
            env(trust(bob, usd(10'000)));
            env(trust(carol, usd(10'000)));
            env(pay(gw, bob, usd(5'000)));

            MPT const s = MPTTester({
                .env = env,
                .issuer = gw,
                .holders = {bob, carol, dan},
                .maxAmt = kMaxMpTokenAmount,
            });
            env(pay(gw, carol, s(480'000'000'000'000'000LL)));
            env.close();

            auto const carolSeq = env.seq(carol);
            env(offer(carol, usd(1'000), s(500'000'000'000'000'000LL)));
            env.close();

            if (payment)
            {
                env(pay(bob, dan, s(1'000'000'000'000'000LL)),
                    Path(~s),
                    Sendmax(usd(100)),
                    Txflags(tfPartialPayment));
                env.close();
                BEAST_EXPECT(env.balance(dan, s) == s(1'000'000'000'000'000LL));
            }
            else
            {
                env(offer(bob, s(1'000'000'000'000'000LL), usd(2)));
                env.close();
                BEAST_EXPECT(env.balance(bob, s) == s(1'000'000'000'000'000LL));
                BEAST_EXPECT(expectOffers(env, bob, 0));
            }

            BEAST_EXPECT(env.balance(bob, usd) == usd(4'998));
            BEAST_EXPECT(env.balance(carol, usd) == usd(2));
            BEAST_EXPECT(env.balance(carol, s) == s(479'000'000'000'000'000LL));
            auto const ask = env.le(keylet::offer(carol.id(), SeqProxy::rawSequence(carolSeq)));
            if (BEAST_EXPECT(ask))
            {
                BEAST_EXPECT((*ask)[sfTakerGets] == s(499'000'000'000'000'000LL));
                BEAST_EXPECT((*ask)[sfTakerPays] == usd(998));
            }
        }
    }

    void
    testBookOffersMPTFunding(FeatureBitset features)
    {
        testcase("book_offers uses MPT issuer capacity, transfer fees, and locks");

        using namespace jtx;

        Account const issuer{"issuer"};
        Account const maker{"maker"};
        Account const buyer{"buyer"};

        // Issuer-owned MPT offers are funded only by remaining issuance
        // capacity. Once ordinary issuance consumes the cap, book_offers must
        // report the stale issuer offer as zero-funded.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), issuer, maker, buyer);
            env.close();

            MPTTester musd(
                {.env = env, .issuer = issuer, .holders = {maker, buyer}, .maxAmt = 100});
            MPT const usd = musd;

            auto const issuerOfferSeq = env.seq(issuer);
            env(offer(issuer, XRP(100), usd(100)));

            musd.pay(issuer, maker, 100);

            auto const issuance = env.le(keylet::mptokenIssuance(usd.mpt()));
            if (!BEAST_EXPECT(issuance))
                return;
            BEAST_EXPECT(issuance->getFieldU64(sfOutstandingAmount) == 100);
            BEAST_EXPECT(issuance->getFieldU64(sfMaximumAmount) == 100);

            env(offer(maker, XRP(200), usd(100)));

            json::Value const jrr = getBookOffers(env, XRP, usd);
            json::Value const& bookOffers = jrr[jss::offers];
            BEAST_EXPECT(bookOffers.isArray());
            if (!BEAST_EXPECT(bookOffers.size() >= 2))
                return;

            json::Value const& issuerOffer = bookOffers[0u];
            BEAST_EXPECT(issuerOffer[sfAccount.jsonName] == issuer.human());
            BEAST_EXPECT(issuerOffer[sfSequence.jsonName] == issuerOfferSeq);
            BEAST_EXPECT(issuerOffer[jss::owner_funds] == "0");
            BEAST_EXPECT(issuerOffer.isMember(jss::taker_gets_funded));
            BEAST_EXPECT(issuerOffer[jss::taker_gets_funded][jss::value] == "0");
            BEAST_EXPECT(issuerOffer.isMember(jss::taker_pays_funded));
            BEAST_EXPECT(issuerOffer[jss::taker_pays_funded] == "0");
        }

        // Multiple issuer-owned MPT offers share the same bounded self-issue
        // capacity. The second offer exercises the cached running balance path
        // after the first offer has consumed part of the issuer's capacity.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), issuer, buyer);
            env.close();

            MPTTester const musd({.env = env, .issuer = issuer, .holders = {buyer}, .maxAmt = 150});
            MPT const usd = musd;

            auto const firstIssuerOfferSeq = env.seq(issuer);
            env(offer(issuer, XRP(100), usd(100)));
            auto const secondIssuerOfferSeq = env.seq(issuer);
            env(offer(issuer, XRP(100), usd(100)));

            json::Value const jrr = getBookOffers(env, XRP, usd);
            json::Value const& bookOffers = jrr[jss::offers];
            BEAST_EXPECT(bookOffers.isArray());
            if (!BEAST_EXPECT(bookOffers.size() >= 2))
                return;

            json::Value const& firstOffer = bookOffers[0u];
            BEAST_EXPECT(firstOffer[sfAccount.jsonName] == issuer.human());
            BEAST_EXPECT(firstOffer[sfSequence.jsonName] == firstIssuerOfferSeq);
            BEAST_EXPECT(firstOffer[jss::owner_funds] == "150");
            BEAST_EXPECT(!firstOffer.isMember(jss::taker_gets_funded));
            BEAST_EXPECT(!firstOffer.isMember(jss::taker_pays_funded));

            json::Value const& secondOffer = bookOffers[1u];
            BEAST_EXPECT(secondOffer[sfAccount.jsonName] == issuer.human());
            BEAST_EXPECT(secondOffer[sfSequence.jsonName] == secondIssuerOfferSeq);
            BEAST_EXPECT(!secondOffer.isMember(jss::owner_funds));
            BEAST_EXPECT(secondOffer.isMember(jss::taker_gets_funded));
            BEAST_EXPECT(secondOffer[jss::taker_gets_funded][jss::value] == "50");
            BEAST_EXPECT(secondOffer.isMember(jss::taker_pays_funded));
            BEAST_EXPECT(secondOffer[jss::taker_pays_funded] == "50000000");
        }

        auto const checkTransferFeeBookOffers = [&](std::uint16_t transferFee, auto&& checkOffers) {
            Env env{*this, features};

            env.fund(XRP(10'000), issuer, maker, buyer);
            env.close();

            MPTTester const musd({
                .env = env,
                .issuer = issuer,
                .holders = {maker, buyer},
                .transferFee = transferFee,
                .pay = 3'000,
            });
            MPT const usd = musd;
            if (transferFee != 0)
                BEAST_EXPECT(musd.checkTransferFee(transferFee));

            auto const firstOfferSeq = env.seq(maker);
            env(offer(maker, XRP(1'500), usd(1'500)));
            auto const secondOfferSeq = env.seq(maker);
            env(offer(maker, XRP(1'500), usd(1'500)));

            json::Value const jrr = getBookOffers(env, XRP, usd);
            json::Value const& bookOffers = jrr[jss::offers];
            BEAST_EXPECT(bookOffers.isArray());
            if (!BEAST_EXPECT(bookOffers.size() == 2))
                return;

            checkOffers(bookOffers, firstOfferSeq, secondOfferSeq);
        };

        // With no MPT transfer fee, two identical maker offers backed by 3000
        // owner funds are both fully funded for 1500 MPT.
        checkTransferFeeBookOffers(
            0,
            [&](json::Value const& bookOffers,
                std::uint32_t firstOfferSeq,
                std::uint32_t secondOfferSeq) {
                for (auto const i : {0u, 1u})
                {
                    json::Value const& offer = bookOffers[i];
                    BEAST_EXPECT(offer[sfAccount.jsonName] == maker.human());
                    BEAST_EXPECT(
                        offer[sfSequence.jsonName] == (i == 0u ? firstOfferSeq : secondOfferSeq));
                    BEAST_EXPECT(!offer.isMember(jss::taker_gets_funded));
                    BEAST_EXPECT(!offer.isMember(jss::taker_pays_funded));
                }
                BEAST_EXPECT(bookOffers[0u][jss::owner_funds] == "3000");
            });

        // With a 50% MPT transfer fee, the first identical maker offer consumes
        // 2250 owner funds, so the second offer can deliver only 500 MPT.
        checkTransferFeeBookOffers(
            50'000,
            [&](json::Value const& bookOffers,
                std::uint32_t firstOfferSeq,
                std::uint32_t secondOfferSeq) {
                json::Value const& firstOffer = bookOffers[0u];
                BEAST_EXPECT(firstOffer[sfAccount.jsonName] == maker.human());
                BEAST_EXPECT(firstOffer[sfSequence.jsonName] == firstOfferSeq);
                BEAST_EXPECT(firstOffer[jss::owner_funds] == "3000");
                BEAST_EXPECT(!firstOffer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(!firstOffer.isMember(jss::taker_pays_funded));

                json::Value const& secondOffer = bookOffers[1u];
                BEAST_EXPECT(secondOffer[sfAccount.jsonName] == maker.human());
                BEAST_EXPECT(secondOffer[sfSequence.jsonName] == secondOfferSeq);
                // A 50% MPT transfer fee leaves only 750 owner funds after
                // the first offer. That can fund 500 MPT delivered to the
                // taker on the same second offer that was fully funded without
                // the transfer fee.
                BEAST_EXPECT(secondOffer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(secondOffer[jss::taker_gets_funded][jss::value] == "500");
                BEAST_EXPECT(secondOffer.isMember(jss::taker_pays_funded));
                BEAST_EXPECT(secondOffer[jss::taker_pays_funded] == "500000000");
            });

        // The running balance charged for an earlier offer must round the
        // owner's fee-grossed cost up, as BookStep does. With the smallest fee
        // (rate 1.00001), a maker holding 3 MPT with two 1-MPT offers pays 2
        // for the first, leaving 1: not enough for the second. Rounding to
        // nearest charged 1 and reported the second offer as fully funded.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), issuer, maker, buyer);
            env.close();

            MPT const usd = MPTTester({
                .env = env,
                .issuer = issuer,
                .holders = {maker, buyer},
                .transferFee = 1,
                .pay = 3,
            });

            auto const firstOfferSeq = env.seq(maker);
            env(offer(maker, XRP(1), usd(1)));
            auto const secondOfferSeq = env.seq(maker);
            env(offer(maker, XRP(1), usd(1)));
            env.close();

            json::Value const jrr = getBookOffers(env, XRP, usd);
            json::Value const& bookOffers = jrr[jss::offers];
            BEAST_EXPECT(bookOffers.isArray());
            if (BEAST_EXPECT(bookOffers.size() == 2))
            {
                json::Value const& firstOffer = bookOffers[0u];
                BEAST_EXPECT(firstOffer[sfSequence.jsonName] == firstOfferSeq);
                BEAST_EXPECT(firstOffer[jss::owner_funds] == "3");
                BEAST_EXPECT(!firstOffer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(!firstOffer.isMember(jss::taker_pays_funded));

                json::Value const& secondOffer = bookOffers[1u];
                BEAST_EXPECT(secondOffer[sfSequence.jsonName] == secondOfferSeq);
                BEAST_EXPECT(secondOffer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(secondOffer[jss::taker_gets_funded][jss::value] == "0");
                BEAST_EXPECT(secondOffer.isMember(jss::taker_pays_funded));
                BEAST_EXPECT(secondOffer[jss::taker_pays_funded] == "0");
            }

            // Execution on the same ledger state agrees: the buyer gets 1 MPT
            // from the first offer, the maker pays 2, and the second offer
            // delivers nothing. (.pay funded the buyer with 3 as well.)
            env(offer(buyer, usd(2), XRP(2)));
            env.close();
            BEAST_EXPECT(env.balance(buyer, usd) == usd(3 + 1));
            BEAST_EXPECT(env.balance(maker, usd) == usd(3 - 2));
        }

        // A large MPT balance used to overflow the fee adjustment. divide()
        // assumes an IOU mantissa, always normalized into [1e15, 1e16), and
        // scales the numerator by 1e17. An MPT mantissa is the raw int64
        // balance, so past ~1.8e17 the scaled quotient leaves uint64 range and
        // throws -- failing the whole RPC with "internal", so one offer owner
        // blanked the entire book for every caller.
        //
        // The quotient itself always fits, because the branch only runs when
        // the rate exceeds parity. The cases below pin that at the edges of
        // the domain rather than leaving it to inspection.
        auto const checkLargeOwnerFunds =
            [&](std::uint16_t transferFee, std::int64_t funds, char const* expectedFunded) {
                Env env{*this, features};
                env.fund(XRP(10'000), issuer, maker, buyer);
                env.close();

                MPT const usd = MPTTester({
                    .env = env,
                    .issuer = issuer,
                    .holders = {maker, buyer},
                    .transferFee = transferFee,
                    .maxAmt = kMaxMpTokenAmount,
                });
                env(pay(issuer, maker, usd(funds)));
                env.close();

                auto const offerSeq = env.seq(maker);
                env(offer(maker, XRP(100), usd(funds)));
                env.close();

                json::Value const jrr = getBookOffers(env, XRP, usd);
                BEAST_EXPECT(!jrr.isMember(jss::error));
                json::Value const& bookOffers = jrr[jss::offers];
                BEAST_EXPECT(bookOffers.isArray());
                if (!BEAST_EXPECT(bookOffers.size() == 1))
                    return;

                json::Value const& offer = bookOffers[0u];
                BEAST_EXPECT(offer[sfAccount.jsonName] == maker.human());
                BEAST_EXPECT(offer[sfSequence.jsonName] == offerSeq);
                BEAST_EXPECT(offer[jss::owner_funds] == std::to_string(funds));
                BEAST_EXPECT(offer[jss::taker_gets_funded][jss::value] == expectedFunded);
            };

        // Above the ~2.77e17 boundary at the maximum transfer rate of 1.5:
        // 3e17 of owner funds covers 2e17 delivered.
        checkLargeOwnerFunds(kMaxTransferFee, 300'000'000'000'000'000LL, "200000000000000000");
        // Large balance at the maximum rate. Kept at 6e18 so that 6e18 * 1.5
        // stays representable: offer crossing's rate-preservation path
        // overflows above that, which is a separate defect from this one.
        checkLargeOwnerFunds(kMaxTransferFee, 6'000'000'000'000'000'000LL, "4000000000000000000");
        // Near-maximum balance at the smallest rate above parity. This is the
        // largest quotient the branch can produce, and the case the old code
        // failed earliest on -- its overflow boundary is lowest, ~1.8e17, when
        // the rate is closest to parity.
        checkLargeOwnerFunds(1, 9'000'000'000'000'000'000LL, "8999910000899991000");

        // An MPT global lock makes book_offers report the locked MPT book
        // liquidity as zero-funded instead of funded.
        {
            Env env{*this, features};

            env.fund(XRP(10'000), issuer, maker, buyer);
            env.close();

            MPTTester musd({
                .env = env,
                .issuer = issuer,
                .holders = {maker, buyer},
                .pay = 100,
                .flags = kMptDexFlags | tfMPTCanLock,
            });
            MPT const usd = musd;

            auto const offerSeq = env.seq(maker);
            env(offer(maker, XRP(100), usd(100)));
            env.close();

            {
                json::Value const jrr = getBookOffers(env, XRP, usd);
                json::Value const& bookOffers = jrr[jss::offers];
                BEAST_EXPECT(bookOffers.isArray());
                if (!BEAST_EXPECT(bookOffers.size() == 1))
                    return;

                json::Value const& offer = bookOffers[0u];
                BEAST_EXPECT(offer[sfAccount.jsonName] == maker.human());
                BEAST_EXPECT(offer[sfSequence.jsonName] == offerSeq);
                BEAST_EXPECT(offer[jss::owner_funds] == "100");
                BEAST_EXPECT(!offer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(!offer.isMember(jss::taker_pays_funded));
            }

            musd.set({.flags = tfMPTLock});

            {
                // The lock does not remove the offer from the ledger;
                // book_offers must report it as zero-funded liquidity.
                auto const bookOffers = getBookOffers(env, XRP, usd)[jss::offers];
                BEAST_EXPECT(bookOffers.isArray() && bookOffers.size() == 1);

                json::Value const& offer = bookOffers[0u];
                BEAST_EXPECT(offer[sfAccount] == maker.human());
                BEAST_EXPECT(offer[sfSequence] == offerSeq);
                BEAST_EXPECT(offer[jss::owner_funds] == "0");
                BEAST_EXPECT(offer.isMember(jss::taker_gets_funded));
                BEAST_EXPECT(offer[jss::taker_gets_funded][jss::value] == "0");
                BEAST_EXPECT(offer.isMember(jss::taker_pays_funded));
                BEAST_EXPECT(offer[jss::taker_pays_funded] == "0");
            }
        }
    }

    // getBookBase hashes raw concatenations of fixed-width fields, so the
    // (Issue,MPT) preimage `currency(20)||mptID(24)||account(20)` and the
    // (MPT,Issue) preimage `mptID(24)||currency(20)||account(20)` are both
    // 64 bytes and collide when the bytes align. An attacker picks the IOU
    // currency, reuses an IOU issuer, and grinds an MPT issuer / sequence;
    // the per-branch discriminator in getBookBase blocks this.
    void
    testBookBaseMixedAssetCollision(FeatureBitset /*features*/)
    {
        testcase("getBookBase: (Issue,MPT) vs (MPT,Issue) preimage collision");

        // Construction recipe:
        //   issuerB last 4 bytes == seq_A; mptID_B = BE(5) || issuerB
        //   currencyA            == mptID_B[0..19] = BE(5) || issuerB[0..15]
        //   issuerA              == currencyB (both 20-byte all-0xBB)
        //   sharedIOUIssuer      == acct_A == acct_B
        AccountID issuerB;
        AccountID issuerA;
        Currency currencyB;
        Currency currencyA;
        AccountID sharedIOUIssuer;
        BEAST_EXPECT(issuerB.parseHex("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA00000007"));
        BEAST_EXPECT(issuerA.parseHex("BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"));
        BEAST_EXPECT(currencyB.parseHex("BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"));
        BEAST_EXPECT(currencyA.parseHex("00000005AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
        BEAST_EXPECT(sharedIOUIssuer.parseHex("CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC"));

        Book const bookA{
            Asset{Issue{currencyA, sharedIOUIssuer}},
            Asset{MPTIssue{0x00000007u, issuerA}},
            std::nullopt};
        Book const bookB{
            Asset{MPTIssue{0x00000005u, issuerB}},
            Asset{Issue{currencyB, sharedIOUIssuer}},
            std::nullopt};

        BEAST_EXPECT(bookA != bookB);
        BEAST_EXPECT(getBookBase(bookA) != getBookBase(bookB));
    }

    // (MPT,MPT) bodies are 48 bytes and can't length-match the 64-byte
    // mixed branches, but tag them too for symmetry/future-proofing; this
    // test also pins the directional asymmetry of an (MPT,MPT) book.
    void
    testBookBaseMptMptDistinct(FeatureBitset /*features*/)
    {
        testcase("getBookBase: (MPT,MPT) distinguishes from mixed branches");

        AccountID issuerX;
        AccountID issuerY;
        Currency currency;
        AccountID iouIssuer;
        BEAST_EXPECT(issuerX.parseHex("1111111111111111111111111111111111111111"));
        BEAST_EXPECT(issuerY.parseHex("2222222222222222222222222222222222222222"));
        BEAST_EXPECT(currency.parseHex("3333333333333333333333333333333333333333"));
        BEAST_EXPECT(iouIssuer.parseHex("4444444444444444444444444444444444444444"));

        Asset const mptX{MPTIssue{1u, issuerX}};
        Asset const mptY{MPTIssue{2u, issuerY}};
        Book const mptBook{mptX, mptY, std::nullopt};
        Book const mixedBook{mptX, Asset{Issue{currency, iouIssuer}}, std::nullopt};
        Book const reversedMptBook{mptY, mptX, std::nullopt};

        BEAST_EXPECT(getBookBase(mptBook) != getBookBase(mixedBook));
        BEAST_EXPECT(getBookBase(mptBook) != getBookBase(reversedMptBook));
    }

    void
    testBookBaseDomainMptDistinct(FeatureBitset /*features*/)
    {
        testcase("getBookBase: domain does not reopen MPT preimage collisions");

        // The type tag is a front prefix and the domain is a 32-byte suffix, so a
        // domain'd book must (a) stay distinct from its public counterpart and
        // (b) preserve the mixed-branch tag distinction that the public case has.
        AccountID issuerX, issuerY, iouIssuer;
        Currency currency;
        BEAST_EXPECT(issuerX.parseHex("1111111111111111111111111111111111111111"));
        BEAST_EXPECT(issuerY.parseHex("2222222222222222222222222222222222222222"));
        BEAST_EXPECT(currency.parseHex("3333333333333333333333333333333333333333"));
        BEAST_EXPECT(iouIssuer.parseHex("4444444444444444444444444444444444444444"));

        UInt256 const domainA = UInt256::fromVoid(
            "\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD"
            "\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD\xDD");

        Asset const mptX{MPTIssue{1u, issuerX}};
        Asset const iou{Issue{currency, iouIssuer}};

        // (a) same pair, public vs domain'd -> distinct directories.
        Book const publicBook{mptX, iou, std::nullopt};
        Book const domainBook{mptX, iou, domainA};
        BEAST_EXPECT(getBookBase(publicBook) != getBookBase(domainBook));

        // (b) mixed-branch tag distinction still holds *with* a domain set:
        //     (MPT,Issue) vs (Issue,MPT), both domain'd, must not collide.
        Book const mi{mptX, iou, domainA};
        Book const im{iou, mptX, domainA};
        BEAST_EXPECT(mi != im);
        BEAST_EXPECT(getBookBase(mi) != getBookBase(im));
    }

    void
    testMPTOfferLargeRateCrossable(FeatureBitset features)
    {
        // A large MPT taker crosses a resting offer in full. Alice's rate
        // (kBigMpt per XRP) used to exceed 2^64 in divide(), so getRate()
        // returned 0 on her side while bob's side was representable. Under
        // MPTokensV2 both sides are representable.
        testcase("MPT Offer large rate - crosses in full");

        using namespace jtx;

        // divide() scales the XRP denominator up to a 1e15 mantissa, so the
        // quotient is kBigMpt * 1e17 / 1e15, above 2^64.
        auto const kBigMpt = 200'000'000'000'000'000LL;

        // Both scenarios are the same trade against the same resting offer,
        // and both execute identically (at bob's price). They differ only in
        // the price alice quotes.
        auto const runScenario = [&](STAmount const& aliceQuote) {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const alice = Account{"alice"};
            auto const bob = Account{"bob"};
            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPT const mpt = MPTTester(
                {.env = env, .issuer = gw, .holders = {alice, bob}, .maxAmt = kMaxMpTokenAmount});

            env(pay(gw, bob, mpt(kBigMpt)));
            env.close();

            // Bob rests the sell side: TakerPays = XRP(1), TakerGets =
            // kBigMpt. getRate(TakerGets, TakerPays) is representable in this
            // direction, so preflight admits it and it rests at a normal
            // quality.
            BEAST_EXPECT(getRate(mpt(kBigMpt), XRP(1)) != 0);
            auto const bobSeq = env.seq(bob);
            env(offer(bob, XRP(1), mpt(kBigMpt)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);

            // Alice takes it from the other side: TakerPays = kBigMpt,
            // TakerGets = her quote.
            BEAST_EXPECT(
                amountFromQuality(getRate(aliceQuote, mpt(kBigMpt))) ==
                STAmount(noIssue(), Number{mpt(kBigMpt).value()} / Number{aliceQuote}));

            auto const bobXrpBefore = env.balance(bob).value().xrp();
            env(offer(alice, mpt(kBigMpt), aliceQuote), Ter(tesSUCCESS));
            env.close();

            // Alice's offer crosses bob's in full, so it never rests.
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(kBigMpt));
            BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) == nullptr);
            BEAST_EXPECT(offersOnAccount(env, alice).empty());
            // And it executes at bob's 1 XRP, whatever alice quoted.
            BEAST_EXPECT(env.balance(bob).value().xrp() == bobXrpBefore + XRP(1).value().xrp());
        };

        // Alice quotes bob's exact price.
        runScenario(XRP(1));
        // Alice quotes a price worse for herself. Same execution as above:
        // she pays 1 XRP for kBigMpt.
        runScenario(XRP(2));
    }

    void
    testMPTOfferLargeRatePartialCross(FeatureBitset features)
    {
        // A large MPT taker crosses PARTIALLY. The crossed portion executes at
        // the resting price, and the residual rests at its true quality. Its
        // rate used to exceed 2^64 in divide(), so getRate() returned 0 and
        // the residual was dropped.
        testcase("MPT Offer large rate - partial cross");

        using namespace jtx;

        auto const kBigMpt = 200'000'000'000'000'000LL;

        Env env{*this, features};
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        env.fund(XRP(10'000), gw, alice, bob);
        env.close();

        MPT const mpt = MPTTester(
            {.env = env, .issuer = gw, .holders = {alice, bob}, .maxAmt = kMaxMpTokenAmount});

        env(pay(gw, bob, mpt(kBigMpt)));
        env.close();

        // Bob rests a sell of kBigMpt for XRP(1) -- representable on his side.
        auto const bobSeq = env.seq(bob);
        env(offer(bob, XRP(1), mpt(kBigMpt)), Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);

        // Alice asks for twice what bob has, at the same price. Her quotient
        // is above 2^64: mantissa ratio 4e17 / 2e15 = 200 > ~184.47.
        BEAST_EXPECT(getRate(XRP(2), mpt(2 * kBigMpt)) != 0);

        auto const aliceXrpBefore = env.balance(alice).value().xrp();
        auto const fee = env.current()->fees().base;

        env(offer(alice, mpt(2 * kBigMpt), XRP(2)), Ter(tesSUCCESS));
        env.close();

        // The half that crossed executed at bob's price...
        BEAST_EXPECT(env.balance(alice, mpt) == mpt(kBigMpt));
        BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) == nullptr);
        BEAST_EXPECT(
            env.balance(alice).value().xrp() == aliceXrpBefore - XRP(1).value().xrp() - fee);
        // ...and the half that did not rests at the same price.
        auto const aliceOffers = offersOnAccount(env, alice);
        if (BEAST_EXPECT(aliceOffers.size() == 1))
        {
            auto const& remainder = *aliceOffers.front();
            BEAST_EXPECT(remainder[sfTakerPays] == mpt(kBigMpt));
            BEAST_EXPECT(remainder[sfTakerGets] == XRP(1));
            BEAST_EXPECT(
                amountFromQuality(getQuality(remainder[sfBookDirectory])) ==
                STAmount(noIssue(), Number{mpt(kBigMpt).value()} / Number{XRP(1).value()}));
        }
        BEAST_EXPECT((*env.le(alice))[sfOwnerCount] == 2);  // MPToken and offer
    }

    void
    testMPTOfferLargeRateTickSizeCross(FeatureBitset features)
    {
        // TickSize plus a large MPT quality plus a counterparty on the book.
        // The rate used to exceed 2^64 in divide(); now it is representable,
        // so the tick-rounding path runs, its divide() takes the same large
        // quotient, and the offer still crosses in full.
        testcase("MPT Offer large rate - tick size with crossing");

        using namespace jtx;

        auto const kBigMpt = 5'000'000'000'000'000'000LL;

        Env env{*this, features};
        auto const gw = Account{"gateway"};
        auto const alice = Account{"alice"};
        auto const bob = Account{"bob"};
        env.fund(XRP(10'000), gw, alice, bob);
        env.close();

        auto const usd = gw["USD"];
        env(trust(alice, usd(1'000)));
        env(pay(gw, alice, usd(100)));
        env.close();

        auto txn = noop(gw);
        txn[sfTickSize.fieldName] = 5;
        env(txn);
        env.close();
        BEAST_EXPECT((*env.le(gw))[sfTickSize] == 5);

        MPT const mpt = MPTTester(
            {.env = env, .issuer = gw, .holders = {alice, bob}, .maxAmt = kMaxMpTokenAmount});
        env(pay(gw, bob, mpt(kBigMpt)));
        env.close();

        // Bob rests the sell side; representable in that direction.
        BEAST_EXPECT(getRate(mpt(kBigMpt), usd(1)) != 0);
        auto const bobSeq = env.seq(bob);
        env(offer(bob, usd(1), mpt(kBigMpt)), Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr);

        // Alice takes it from the other side, with the tick size in force on
        // her TakerGets.
        BEAST_EXPECT(getRate(usd(1), mpt(kBigMpt)) != 0);
        env(offer(alice, mpt(kBigMpt), usd(1)), Ter(tesSUCCESS));
        env.close();

        BEAST_EXPECT(env.balance(alice, mpt) == mpt(kBigMpt));
        BEAST_EXPECT(env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) == nullptr);
        BEAST_EXPECT(offersOnAccount(env, alice).empty());
    }

    void
    testMPTOfferLargeRateFlags(FeatureBitset features)
    {
        // tfImmediateOrCancel and tfFillOrKill with a large MPT quality whose
        // quotient is above 2^64 in divide(). Fill-or-kill disables partial
        // payment (OfferCreate.cpp: flowCross is passed !tfFillOrKill), so a
        // not-fully-fillable offer crosses nothing and is killed.
        testcase("MPT Offer large rate - IOC and FoK");

        using namespace jtx;

        auto const kBigMpt = 200'000'000'000'000'000LL;

        auto const runScenario = [&](std::uint32_t flags, TER expected) {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const alice = Account{"alice"};
            auto const bob = Account{"bob"};
            env.fund(XRP(10'000), gw, alice, bob);
            env.close();

            MPT const mpt = MPTTester(
                {.env = env, .issuer = gw, .holders = {alice, bob}, .maxAmt = kMaxMpTokenAmount});
            env(pay(gw, bob, mpt(kBigMpt)));
            env.close();

            auto const bobSeq = env.seq(bob);
            env(offer(bob, XRP(1), mpt(kBigMpt)), Ter(tesSUCCESS));
            env.close();

            // Asking for twice what bob has forces a partial cross, so the
            // flag handling -- not the fully-crossed early return -- decides.
            BEAST_EXPECT(getRate(XRP(2), mpt(2 * kBigMpt)) != 0);
            env(offer(alice, mpt(2 * kBigMpt), XRP(2), flags), Ter(expected));
            env.close();

            auto const bobOfferLive =
                env.le(keylet::offer(bob.id(), SeqProxy::rawSequence(bobSeq))) != nullptr;
            if (isTesSuccess(expected))
            {
                // Immediate-or-cancel: the crossed part is kept, the rest is
                // cancelled.
                BEAST_EXPECT(env.balance(alice, mpt) == mpt(kBigMpt));
                BEAST_EXPECT(!bobOfferLive);
            }
            else
            {
                // Fill-or-kill: the offer is not fully fillable, so nothing
                // crosses at all and bob's offer survives untouched.
                BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));
                BEAST_EXPECT(bobOfferLive);
            }
            BEAST_EXPECT(offersOnAccount(env, alice).empty());
        };

        runScenario(tfImmediateOrCancel, tesSUCCESS);
        runScenario(tfFillOrKill, tecKILLED);
    }

    void
    testAll(FeatureBitset features)
    {
        testCanceledOffer(features);
        testRmFundedOffer(features);
        testTinyPayment(features);
        testXRPTinyPayment(features);
        testInsufficientReserve(features);
        testFillModes(features);
        testMalformed(features);
        testExpiration(features);
        testUnfundedCross(features);
        testSelfCross(false, features);
        testSelfCross(true, features);
        testNegativeBalance(features);
        testOfferCrossWithXRP(true, features);
        testOfferCrossWithXRP(false, features);
        testOfferCrossWithLimitOverride(features);
        testOfferAcceptThenCancel(features);
        testCurrencyConversionEntire(features);
        testCurrencyConversionIntoDebt(features);
        testCurrencyConversionInParts(features);
        testCrossCurrencyStartXRP(features);
        testCrossCurrencyEndXRP(features);
        testCrossCurrencyBridged(features);
        testBridgedSecondLegDry(features);
        testOfferFeesConsumeFunds(features);
        testOfferCreateThenCross(features);
        testSellFlagBasic(features);
        testSellFlagExceedLimit(features);
        testGatewayCrossCurrency(features);
        testPartialCross(features);
        testXRPDirectCross(features);
        testDirectCross(features);
        testBridgedCross(features);
        testSellOffer(features);
        testSellWithFillOrKill(features);
        testTransferRateOffer(features);
        testTransferRateOverflowOffer(features);
        testSelfCrossOffer(features);
        testSelfIssueOffer(features);
        testDirectToDirectPath(features);
        testSelfCrossLowQualityOffer(features);
        testOfferInScaling(features);
        testOfferInScalingWithXferRate(features);
        testSelfPayXferFeeOffer(features);
        testSelfPayUnlimitedFunds(features);
        testRequireAuth(features);
        testMissingAuth(features);
        testSelfAuth(features);
        testDeletedOfferIssuer(features);
        testTicketOffer(features);
        testTicketCancelOffer(features);
        testMPTAMMLimitQualityRounding(features);
        testRmSmallIncreasedQOffersXRP(features);
        testRmSmallIncreasedQOffersMPT(features);
        testMPTIssuerOfferUsesRemainingCapacity(features);
        testMPTOfferFeeZeroOutRemoved(features);
        testMPTOfferFeeZeroOutUnblocksBook(features);
        testMPTHolderOfferFeeZeroOutUnblocksBook(features);
        testMPTIssuerOfferZeroSelfDebit(features);
        testIOUOfferFeeZeroOutSlice(features);
        testMPTOfferFeeZeroInRemoved(features);
        testMPTOfferFeeZeroInUnblocksBook(features);
        testMPTOfferFeePartialInStillFills(features);
        testMPTOfferFundsLimitedOwnerPays(features);
        testMPTOfferFundsLimitedDustUnblocksBook(features);
        testXRPOfferFeeZeroInSlice(features);
        testMPTOfferLargeTakerPaysQuality(features);
        testPartiallyFundedMPTInputOfferZeroInput(features);
        testDestroyedMPTIssuanceBookInput(features);
        testFillOrKill(features);
        testTickSize(features);
        testMPTOfferZeroRate(features);
        testMPTOfferLargeRateCrossable(features);
        testMPTOfferLargeRatePartialCross(features);
        testMPTOfferLargeRateTickSizeCross(features);
        testMPTOfferLargeRemainderCross(features);
        testPartiallyFundedLargeMPTAsk(features);
        testMPTOfferLargeRateFlags(features);
        testZeroRateXrpIouOffer(features);
        testBookOffersMPTFunding(features);
        testAutoCreateReserve(features);
        testBookBaseMixedAssetCollision(features);
        testBookBaseMptMptDistinct(features);
        testBookBaseDomainMptDistinct(features);
    }

    void
    testPersistentDeleteIssuerSelfIssue(FeatureBitset features)
    {
        // The issuer's two USD offers share its self-issue capacity. Flow takes
        // the direct offer first, then finds the bridged offer unfunded. When
        // the fill-or-kill offer fails, the capacity is restored, so the
        // bridged offer stays.
        testcase("Persistent delete: MPT issuer self-issue capacity");
        using namespace jtx;

        Env env{*this, features};
        Account const issuer{"issuer"};
        Account const buyer{"buyer"};
        Account const ed{"ed"};
        env.fund(XRP(10'000), issuer, buyer, ed);
        env.close();

        MPTTester const meur({.env = env, .issuer = issuer, .holders = {buyer}, .maxAmt = 10});
        MPT const eur = meur;
        IOU const usd = issuer["USD"];
        env(trust(buyer, usd(100)));
        env(trust(ed, usd(100)));
        env(pay(issuer, buyer, usd(100)));
        env.close();

        auto const directOffer = keylet::offer(issuer, SeqProxy::rawSequence(env.seq(issuer)));
        env(offer(issuer, usd(9), eur(10)));
        auto const bridgedOffer = keylet::offer(issuer, SeqProxy::rawSequence(env.seq(issuer)));
        env(offer(issuer, XRP(10), eur(10)));
        env(offer(ed, usd(10), XRP(10)));
        env.close();

        env(offer(buyer, eur(20), usd(20)), Txflags(tfFillOrKill), Ter(tecKILLED));
        env.close();
        BEAST_EXPECT(env.le(directOffer));
        BEAST_EXPECT(env.le(bridgedOffer));
    }

    void
    testPersistentDeleteIssuerOwnOffer(FeatureBitset features)
    {
        // An MPT issuer can place an offer without a balance, but the offer
        // stream funds it with its remaining self-issue capacity. Once the
        // issuer has paid out the maximum amount, the offer is dead. The
        // replay after tecKILLED removes it, whatever the amendment.
        testcase("Persistent delete: MPT issuer own offer without capacity");
        using namespace jtx;

        Env env{*this, features};
        Account const issuer{"issuer"};
        Account const holder{"holder"};
        env.fund(XRP(10'000), issuer, holder);
        env.close();

        MPTTester const meur({.env = env, .issuer = issuer, .holders = {holder}, .maxAmt = 10});
        MPT const eur = meur;

        auto const issuerOffer = keylet::offer(issuer, SeqProxy::rawSequence(env.seq(issuer)));
        env(offer(issuer, XRP(10), eur(10)));
        env.close();
        BEAST_EXPECT(env.le(issuerOffer));

        env(pay(issuer, holder, eur(10)));
        env.close();

        env(offer(issuer, eur(10), XRP(10)), Txflags(tfFillOrKill), Ter(tecKILLED));
        env.close();
        BEAST_EXPECT(!env.le(issuerOffer));
    }

    void
    run() override
    {
        using namespace jtx;
        static FeatureBitset const kAll{testableAmendments()};
        testAll(kAll);
        testPersistentDeleteIssuerSelfIssue(kAll - fixCleanup3_5_1);
        testPersistentDeleteIssuerSelfIssue(kAll);
        testPersistentDeleteIssuerOwnOffer(kAll - fixCleanup3_5_1);
        testPersistentDeleteIssuerOwnOffer(kAll);
    }
};

BEAST_DEFINE_TESTSUITE_PRIO(OfferMPT, tx, xrpl, 2);

}  // namespace xrpl::test
