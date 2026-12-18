#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/acctdelete.h>
#include <test/jtx/amount.h>
#include <test/jtx/delegate.h>
#include <test/jtx/fee.h>
#include <test/jtx/flags.h>
#include <test/jtx/mpt.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/paychan.h>
#include <test/jtx/rate.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/jtx/ter.h>
#include <test/jtx/trust.h>
#include <test/jtx/txflags.h>
#include <test/jtx/vault.h>

#include <xrpld/rpc/detail/RPCHelpers.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/ledger/helpers/RippleStateHelpers.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/MPTIssue.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::test {
struct PayChanToken_test : public beast::unit_test::Suite
{
    /**
     * Sign `authAmt` for `chan` with channel_authorize, check the signature
     * against jtx signClaimAuth and channel_verify, then submit it in a
     * PaymentChannelClaim from `dst`.
     */
    void
    checkAuthVerifyRPC(
        jtx::Env& env,
        jtx::Account const& src,
        jtx::Account const& dst,
        uint256 const& chan,
        STAmount const& authAmt,
        STAmount const& otherAmt)
    {
        using namespace jtx;

        auto const chanStr = to_string(chan);
        auto const pkStr = toBase58(TokenType::AccountPublic, src.pk());
        auto const jvAmount = authAmt.getJson(JsonOptions::Values::None);
        auto const expectedSig = strHex(paychan::signClaimAuth(src.pk(), src.sk(), chan, authAmt));

        auto authorize = [&](json::Value const& amount) {
            json::Value args{json::ValueType::Object};
            args[jss::channel_id] = chanStr;
            args[jss::secret] = src.name();
            args[jss::amount] = amount;
            return env.rpc("json", "channel_authorize", to_string(args))[jss::result];
        };
        auto verify = [&](json::Value const& amount, std::string const& sig) {
            json::Value args{json::ValueType::Object};
            args[jss::channel_id] = chanStr;
            args[jss::public_key] = pkStr;
            args[jss::amount] = amount;
            args[jss::signature] = sig;
            return env.rpc("json", "channel_verify", to_string(args))[jss::result];
        };

        // JSON request: the signature matches signClaimAuth and verifies
        auto const rs = authorize(jvAmount);
        auto const sig = rs[jss::signature].asString();
        BEAST_EXPECT(sig == expectedSig);
        BEAST_EXPECT(verify(jvAmount, sig)[jss::signature_verified].asBool());

        // Command line: the amount argument carries the JSON object
        {
            auto const rsCli =
                env.rpc("channel_authorize", src.name(), chanStr, to_string(jvAmount));
            BEAST_EXPECT(rsCli[jss::result][jss::signature].asString() == expectedSig);
            auto const rvCli = env.rpc("channel_verify", pkStr, chanStr, to_string(jvAmount), sig);
            BEAST_EXPECT(rvCli[jss::result][jss::signature_verified].asBool());
        }

        // A different amount or asset, or a drops string, does not verify
        auto const expectNotVerified = [&](json::Value const& amount) {
            auto const verified = verify(amount, sig)[jss::signature_verified];
            BEAST_EXPECT(verified.isBool() && !verified.asBool());
        };
        expectNotVerified(otherAmt.getJson(JsonOptions::Values::None));
        expectNotVerified("10");

        // Malformed amount objects
        auto const expectMalformed = [&](json::Value const& amount) {
            BEAST_EXPECT(authorize(amount)[jss::error] == "channelAmtMalformed");
            BEAST_EXPECT(verify(amount, sig)[jss::error] == "channelAmtMalformed");
        };
        {
            json::Value xrpObject{json::ValueType::Object};
            xrpObject[jss::currency] = "XRP";
            xrpObject[jss::value] = "10";
            expectMalformed(xrpObject);
        }
        {
            auto negative = jvAmount;
            negative[jss::value] = "-" + jvAmount[jss::value].asString();
            expectMalformed(negative);
        }
        {
            auto badValue = jvAmount;
            badValue[jss::value] = "ten";
            expectMalformed(badValue);
        }
        if (authAmt.holds<Issue>())
        {
            auto noIssuer = jvAmount;
            noIssuer.removeMember(jss::issuer);
            expectMalformed(noIssuer);
        }
        else
        {
            auto fractional = jvAmount;
            fractional[jss::value] = "1.5";
            expectMalformed(fractional);
        }
        {
            json::Value array{json::ValueType::Array};
            array.append(jvAmount[jss::value]);
            expectMalformed(array);
        }
        {
            auto const rvCli = env.rpc("channel_verify", pkStr, chanStr, "{\"value\":", sig);
            BEAST_EXPECT(rvCli[jss::error] == "channelAmtMalformed");
        }

        // PaymentChannelClaim accepts the RPC signature
        auto const sigBlob = strUnHex(sig);
        BEAST_EXPECT(sigBlob);
        if (!sigBlob)
            return;
        env(paychan::claim(dst, chan, authAmt, authAmt, makeSlice(*sigBlob), src.pk()),
            Ter(tesSUCCESS));
        env.close();
        BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == authAmt);
    }

    void
    testIOUEnablement(FeatureBitset features)
    {
        testcase("IOU Enablement");

        using namespace jtx;
        using namespace std::chrono;

        for (bool const withTokenPaychan : {false, true})
        {
            auto const amend = withTokenPaychan ? features : features - featureTokenPaychan;
            Env env{*this, amend};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const openResult = withTokenPaychan ? Ter(tesSUCCESS) : Ter(temBAD_AMOUNT);
            auto const closeResult = withTokenPaychan ? Ter(tesSUCCESS) : Ter(tecNO_TARGET);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk), openResult);
            env.close();
            env(paychan::fund(alice, chan, usd(1'000)), openResult);
            env.close();
            env(paychan::claim(bob, chan), Txflags(tfClose), closeResult);
            env.close();
        }
    }

    void
    testIOUAllowLockingFlag(FeatureBitset features)
    {
        testcase("IOU Allow Locking Flag");

        using namespace jtx;
        using namespace std::chrono;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        env.fund(XRP(5000), alice, bob, gw);
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(10'000), alice, bob);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env(pay(gw, bob, usd(5'000)));
        env.close();

        // Create PayChan
        auto const pk = alice.pk();
        auto const settleDelay = 100s;
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, usd(1'000), settleDelay, pk), Ter(tesSUCCESS));
        env.close();

        // Clear the asfAllowTrustLineLocking flag
        env(fclear(gw, asfAllowTrustLineLocking));
        env.close();
        env.require(Nflags(gw, asfAllowTrustLineLocking));

        // Cannot Create PayChan without asfAllowTrustLineLocking
        env(paychan::create(alice, bob, usd(1'000), settleDelay, pk), Ter(tecNO_PERMISSION));
        env.close();

        // Cannot Fund PayChan without asfAllowTrustLineLocking; funding is
        // subject to the same issuer controls as create
        env(paychan::fund(alice, chan, usd(1'000)), Ter(tecNO_PERMISSION));
        env.close();

        // Can claim the paychan created before the flag was cleared
        auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1'000));
        env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), alice.pk()),
            Ter(tesSUCCESS));
        env.close();
    }

    void
    testIOUCreatePreflight(FeatureBitset features)
    {
        testcase("IOU Create Preflight");
        using namespace test::jtx;
        using namespace std::literals;

        // temBAD_FEE: Exercises invalid preflight1.
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, usd(1), settleDelay, pk),
                Fee(XRP(-1)),
                Ter(temBAD_FEE));
            env.close();
        }

        // temBAD_AMOUNT: amount <= 0
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, usd(-1), settleDelay, pk), Ter(temBAD_AMOUNT));
            env.close();
        }

        // temBAD_CURRENCY: badCurrency() == amount.getCurrency()
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const bad = IOU(gw, badCurrency());
            env.fund(XRP(5'000), alice, bob, gw);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, bad(1), settleDelay, pk), Ter(temBAD_CURRENCY));
            env.close();
        }
    }

    void
    testIOUCreatePreclaim(FeatureBitset features)
    {
        testcase("IOU Create Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_PERMISSION: issuer is the same as the account
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);

            env(paychan::create(gw, alice, usd(1), 100s, alice.pk()), Ter(tecNO_PERMISSION));
            env.close();
        }

        // tecNO_ISSUER: Issuer does not exist
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob);
            env.close();
            env.memoize(gw);

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecNO_ISSUER));
            env.close();
        }

        // tecNO_PERMISSION: asfAllowTrustLineLocking is not set
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5000)));
            env(pay(gw, bob, usd(5000)));
            env.close();

            env(paychan::create(gw, alice, usd(1), 100s, alice.pk()), Ter(tecNO_PERMISSION));
            env.close();
        }

        // tecNO_LINE: account does not have a trustline to the issuer
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecNO_LINE));
            env.close();
        }

        // tecNO_PERMISSION: Not testable
        // tecNO_PERMISSION: Not testable
        // tecNO_AUTH: requireAuth
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfRequireAuth));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecNO_AUTH));
            env.close();
        }

        // tecNO_AUTH: requireAuth
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            auto const aliceUSD = alice["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfRequireAuth));
            env.close();
            env(trust(gw, aliceUSD(10'000)), Txflags(tfSetfAuth));
            env.trust(usd(10'000), alice, bob);
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecNO_AUTH));
            env.close();
        }

        // tecFROZEN: account is frozen
        {
            // Env Setup
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // set freeze on alice trustline
            env(trust(gw, usd(10'000), alice, tfSetFreeze));
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecFROZEN));
            env.close();
        }

        // tecFROZEN: dest is frozen
        {
            // Env Setup
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze));
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecFROZEN));
            env.close();
        }

        // tecINSUFFICIENT_FUNDS
        {
            // Env Setup
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();

            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tecINSUFFICIENT_FUNDS));
            env.close();
        }

        // tecINSUFFICIENT_FUNDS
        {
            // Env Setup
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            env(paychan::create(alice, bob, usd(10'001), 100s, alice.pk()),
                Ter(tecINSUFFICIENT_FUNDS));
            env.close();
        }

        // tecPRECISION_LOSS
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100000000000000000), alice);
            env.trust(usd(100000000000000000), bob);
            env.close();
            env(pay(gw, alice, usd(10000000000000000)));
            env(pay(gw, bob, usd(1)));
            env.close();

            // With a larger mantissa the amounts remain addable
            bool const largeMantissa = features[featureSingleAssetVault] ||
                features[featureLendingProtocol] || features[featureMPTokensV2];

            // alice cannot create paychan for 1/10 iou - precision loss
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()),
                Ter(largeMantissa ? (TER)tesSUCCESS : (TER)tecPRECISION_LOSS));
            env.close();
        }
    }

    void
    testIOUFundPreflight(FeatureBitset features)
    {
        testcase("IOU Fund Preflight");
        using namespace test::jtx;
        using namespace std::literals;

        // temBAD_AMOUNT: amount <= 0
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::fund(alice, chan, usd(0)), Ter(temBAD_AMOUNT));
            env(paychan::fund(alice, chan, usd(-1)), Ter(temBAD_AMOUNT));
            env.close();
        }

        // temBAD_CURRENCY: badCurrency() == amount.getCurrency()
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const bad = IOU(gw, badCurrency());
            env.fund(XRP(5'000), alice, bob, gw);

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::fund(alice, chan, bad(1)), Ter(temBAD_CURRENCY));
            env.close();
        }
    }

    void
    testIOUFundPreclaim(FeatureBitset features)
    {
        testcase("IOU Fund Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_ENTRY: channel does not exist
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::fund(alice, chan, usd(100)), Ter(tecNO_ENTRY));
            env.close();

            // Nothing was locked
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(5'000));
        }

        // tecWRONG_ASSET: funding must use the channel's asset
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            auto const eur = gw["EUR"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.trust(eur(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, alice, eur(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(alice, chan, eur(100)), Ter(tecWRONG_ASSET));
            env(paychan::fund(alice, chan, XRP(100)), Ter(tecWRONG_ASSET));
            env.close();

            // The channel is unchanged and nothing was locked
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
            BEAST_EXPECT(env.balance(alice, usd) == usd(4'000));
            BEAST_EXPECT(env.balance(alice, eur) == eur(5'000));
        }
    }

    void
    testIOUFundDoApply(FeatureBitset features)
    {
        testcase("IOU Fund Do Apply");
        using namespace test::jtx;
        using namespace std::literals;

        // tesSUCCESS: a token fund locks no XRP, so a source below its XRP
        // reserve after the fee may still fund
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            auto const target = env.current()->fees().accountReserve(ownerCount(env, alice), 1) +
                baseFee - drops(1);
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env.close();
            BEAST_EXPECT(env.balance(alice) == target);

            env(paychan::fund(alice, chan, usd(100)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'100));
            BEAST_EXPECT(env.balance(alice, usd) == usd(3'900));
        }

        // tecNO_PERMISSION: only the channel owner may fund
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(bob, chan, usd(100)), Ter(tecNO_PERMISSION));
            env.close();

            // The channel is unchanged and bob's funds were not locked
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
            BEAST_EXPECT(env.balance(bob, usd) == usd(5'000));
        }

        // tecNO_PERMISSION: new expiration below the minimum
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(alice, chan, usd(100), env.now() + 1s), Ter(tecNO_PERMISSION));
            env.close();

            // The expiration was not set and no funds were locked
            auto const slep = env.current()->read({ltPAYCHAN, chan});
            if (BEAST_EXPECT(slep))
                BEAST_EXPECT(!slep->isFieldPresent(sfExpiration));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));
            BEAST_EXPECT(env.balance(alice, usd) == usd(4'000));
        }

        // expired channel: funding closes the channel and refunds the locked
        // tokens to the source
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk(), env.now() + 2s),
                Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(4'000));

            // Passing the CancelAfter time closes the channel instead
            env.close();
            env(paychan::fund(alice, chan, usd(100)), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(5'000));
        }

        // tesSUCCESS: funding accumulates into the channel amount
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(alice, chan, usd(500)), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'500));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
            BEAST_EXPECT(env.balance(alice, usd) == usd(3'500));
        }
    }

    void
    testIOUFundAfterFreeze(FeatureBitset features)
    {
        testcase("IOU Fund After Freeze");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // Fund channel after destination is frozen
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            env(trust(gw, usd(100'000), bob, tfSetFreeze));
            env.close();

            // Cannot fund a channel whose destination is frozen; funding is
            // subject to the same issuer controls as create
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, usd(1'000)), Ter(tecFROZEN));
            env.close();

            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));

            // The destination can still claim funds locked before the freeze
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(500));
            env(paychan::claim(bob, chan, usd(500), usd(500), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();
        }

        // Fund channel after sender frozen
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            env(trust(gw, usd(100'000), alice, tfSetFreeze));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, usd(1'000)), Ter(tecFROZEN));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));
        }

        // Close channel refund with deep frozen sender
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();
            auto const preAlice = env.balance(alice, usd);

            env(trust(gw, usd(100'000), alice, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAlice + usd(1'000));
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
        }
    }

    void
    testIOUFundIssuerControls(FeatureBitset features)
    {
        testcase("IOU Fund Issuer Controls");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // tecINSUFFICIENT_FUNDS: cannot fund more than the spendable balance
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(2'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            // alice pays away the rest of her spendable balance
            env(pay(alice, bob, usd(900)));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, usd(1'000)), Ter(tecINSUFFICIENT_FUNDS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));

            // funding the spendable balance still works
            env(paychan::fund(alice, chan, usd(100)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'100));
        }

        // tecPRECISION_LOSS: cannot fund an amount the channel amount cannot
        // absorb, even when the source's spendable balance can: the sum
        // rounds back to the unchanged channel amount.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100000000000000000), alice);
            env.trust(usd(100000000000000000), bob);
            env.close();
            env(pay(gw, alice, usd(10000000000000000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1000000000000000), settleDelay, pk));
            env.close();

            // alice pays away most of her balance so her small spendable
            // amount passes the helper's canAdd(spendable, amount) check
            env(pay(alice, bob, usd(8999999999999995)));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(5));

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, usd(0.001)), Ter(tecPRECISION_LOSS));
            env.close();

            // neither the channel amount nor alice's balance changed
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1000000000000000));
            BEAST_EXPECT(env.balance(alice, usd) == usd(5));
        }

        // tecPRECISION_LOSS: an IOU sum that rounds to a different nonzero
        // increase is rejected, not only one rounded away entirely
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100000000000000000), alice);
            env.trust(usd(100000000000000000), bob);
            env.close();
            env(pay(gw, alice, usd(10000000000000000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1234567890123456), settleDelay, pk));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const balance = env.balance(alice, usd);

            // 1234567890123456 + 6000.25 needs 18 digits, so the sum rounds
            // under either mantissa size
            env(paychan::fund(alice, chan, usd(6000.25)), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1234567890123456));
            BEAST_EXPECT(env.balance(alice, usd) == balance);

            // an exact sum is accepted
            env(paychan::fund(alice, chan, usd(6000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1234567890129456));
        }

        // tecPRECISION_LOSS: a channel holding a dust amount cannot be funded
        // with a much larger one. The sum rounds the dust away while
        // subtracting the channel amount from it still gives back the funded
        // amount.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            STAmount const dust{usd.issue(), 15, -19};
            env(pay(gw, alice, STAmount{usd.issue(), 20, -19}));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, dust, settleDelay, pk));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == dust);

            env(pay(gw, alice, usd(100)));
            env.close();
            auto const balance = env.balance(alice, usd);

            env(paychan::fund(alice, chan, usd(1)), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == dust);
            BEAST_EXPECT(env.balance(alice, usd) == balance);
        }

        // tecPRECISION_LOSS: a fund whose sum with the channel amount exceeds
        // the largest IOU value is rejected
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            STAmount const max{usd.issue(), STAmount::kMaxValue, STAmount::kMaxOffset};
            env.trust(max, alice);
            env.trust(max, bob);
            env.close();
            env(pay(gw, alice, max));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, max, settleDelay, pk));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == max);

            env(pay(gw, alice, max));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == max);

            env(paychan::fund(alice, chan, max), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == max);
            BEAST_EXPECT(env.balance(alice, usd) == max);
        }

        // tecPRECISION_LOSS: a fund whose sum is exact but whose new amount
        // less the claimed balance is not. 1e5 + 9.9999e19 is exactly 1e20,
        // and 1e20 - 1 needs 20 digits, so a close would refund 1e20.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            STAmount const limit{usd.issue(), 1, 21};
            env.trust(limit, alice);
            env.trust(limit, bob);
            env.close();
            env(pay(gw, alice, STAmount{usd.issue(), 1, 20}));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(100'000), settleDelay, pk));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::claim(alice, chan, usd(1), usd(1)));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(1));
            auto const balance = env.balance(alice, usd);

            STAmount const fund{usd.issue(), 99999, 15};
            BEAST_EXPECT(isExactSum(usd(100'000), fund));
            env(paychan::fund(alice, chan, fund), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(100'000));
            BEAST_EXPECT(env.balance(alice, usd) == balance);

            // a fund that keeps the remainder exact is accepted
            env(paychan::fund(alice, chan, usd(100'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(200'000));
        }
    }

    void
    testIOUClaimPreclaim(FeatureBitset features)
    {
        testcase("IOU Claim Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_AUTH: requireAuth set: dest not authorized
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            auto const aliceUSD = alice["USD"];
            auto const bobUSD = bob["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfRequireAuth));
            env.close();
            env(trust(gw, aliceUSD(10'000)), Txflags(tfSetfAuth));
            env(trust(gw, bobUSD(10'000)), Txflags(tfSetfAuth));
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(pay(bob, gw, usd(10'000)));
            env(trust(gw, bobUSD(0)), Txflags(tfSetfAuth));
            env(trust(bob, usd(0)));
            env.close();

            env.trust(usd(10'000), bob);
            env.close();

            // bob cannot claim because he is not authorized
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1));
            env(paychan::claim(bob, chan, usd(1), usd(1), Slice(sig), alice.pk()), Ter(tecNO_AUTH));
            env.close();
        }

        // tecFROZEN: issuer has deep frozen the dest
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze | tfSetDeepFreeze));

            // bob cannot claim because of deep freeze
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1));
            env(paychan::claim(bob, chan, usd(1), usd(1), Slice(sig), alice.pk()), Ter(tecFROZEN));
            env.close();
        }

        // tecNO_TARGET / tecWRONG_ASSET: channel must exist and the claimed
        // balance and amount must use the channel's asset
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            auto const eur = gw["EUR"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.trust(eur(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, alice, eur(5'000)));
            env.close();

            // tecNO_TARGET: channel does not exist
            auto const noChan = paychan::channel(bob, alice, env.seq(bob));
            env(paychan::claim(alice, noChan, usd(10), usd(10)), Ter(tecNO_TARGET));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // tecWRONG_ASSET: claims must use the channel's asset
            env(paychan::claim(alice, chan, eur(10), eur(10)), Ter(tecWRONG_ASSET));
            env(paychan::claim(alice, chan, XRP(10), XRP(10)), Ter(tecWRONG_ASSET));

            // tecWRONG_ASSET: an Amount of a different asset is rejected
            // even without a Balance
            env(paychan::claim(bob, chan, std::nullopt, eur(10)),
                Txflags(tfClose),
                Ter(tecWRONG_ASSET));
            env.close();

            // The channel is unchanged and bob received nothing
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
            BEAST_EXPECT(env.balance(bob, usd) == usd(0));
            BEAST_EXPECT(env.balance(bob, eur) == eur(0));
        }
    }

    void
    testIOUClaimDoApply(FeatureBitset features)
    {
        testcase("IOU Claim Do Apply");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_LINE_INSUF_RESERVE: insufficient reserve to create line
        {
            Env env{*this, features};
            auto const acctReserve = env.current()->fees().accountReserve(0, 1);
            auto const incReserve = env.current()->fees().increment;
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, gw);
            env.fund(acctReserve + (incReserve - 1), bob);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // bob cannot claim because insufficient reserve to create line
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1));
            env(paychan::claim(bob, chan, usd(1), usd(1), Slice(sig), alice.pk()),
                Ter(tecNO_LINE_INSUF_RESERVE));
            env.close();
        }

        // tecNO_LINE: alice submits; claim IOU not created
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // alice cannot claim because bob does not have a trustline
            env(paychan::claim(alice, chan, usd(1), usd(1)), Ter(tecNO_LINE));
            env.close();
        }

        // tecLIMIT_EXCEEDED: alice submits; IOU Limit < balance + amount
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(1000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(1000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(5), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env.trust(usd(1), bob);
            env.close();

            // alice cannot claim because bobs limit is too low
            env(paychan::claim(alice, chan, usd(5), usd(5)), Ter(tecLIMIT_EXCEEDED));
            env.close();
        }

        // tesSUCCESS: bob submits; IOU Limit < balance + amount
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(1000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(1000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(5), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env.trust(usd(1), bob);
            env.close();

            auto const bobPreLimit = env.limit(bob, usd);

            // bob can claim even if bobs limit is too low; the limit only
            // protects against unsolicited holdings and bob consents by
            // submitting the claim himself
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(5));
            env(paychan::claim(bob, chan, usd(5), usd(5), Slice(sig), alice.pk()), Ter(tesSUCCESS));
            env.close();

            // bob received the claimed amount; his limit is not changed
            BEAST_EXPECT(env.balance(bob, usd) == usd(5));
            BEAST_EXPECT(env.limit(bob, usd) == bobPreLimit);
        }

        // tecPRECISION_LOSS: a claim whose unclaimed remainder is not exact.
        // 1e20 - 1 needs 20 digits, so a close would refund 1e20 after
        // paying 1.
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            STAmount const limit{usd.issue(), 1, 21};
            STAmount const amount{usd.issue(), 1, 20};
            env.trust(limit, alice, bob);
            env.close();
            env(pay(gw, alice, amount));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, amount, 100s, alice.pk()));
            env.close();

            env(paychan::claim(alice, chan, usd(1), usd(1)), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
            BEAST_EXPECT(env.balance(bob, usd) == usd(0));

            // a claim that leaves an exact remainder is paid, and the close
            // refunds exactly the remainder
            env(paychan::claim(alice, chan, usd(100'000), usd(100'000)));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(100'000));
            BEAST_EXPECT(env.balance(bob, usd) == usd(100'000));

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(
                env.balance(alice, usd) ==
                STAmount(usd.issue(), std::uint64_t{999999999999999}, 5));
        }

        // tecPRECISION_LOSS: a claim whose payout is not exact. At the IOU
        // exponent floor the remainder 2000000000000001e-96 - r and
        // 2000000000000001e-96 - b are both exact, but r - b = 1e-96 is
        // below the smallest representable IOU value and rounds to zero.
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, bob, gw);
            env.close();
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            STAmount const amount{usd.issue(), std::uint64_t{2000000000000001}, -96};
            STAmount const first{usd.issue(), std::uint64_t{1000000000000000}, -96};
            STAmount const second{usd.issue(), std::uint64_t{1000000000000001}, -96};
            env.trust(amount, alice, bob);
            env.close();
            env(pay(gw, alice, amount));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, amount, 100s, alice.pk()));
            env.close();

            env(paychan::claim(alice, chan, first, first));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == first);
            BEAST_EXPECT(env.balance(bob, usd) == first);

            env(paychan::claim(alice, chan, second, second), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == first);
            BEAST_EXPECT(env.balance(bob, usd) == first);
        }
    }

    void
    testIOUCloseRefundSponsoredLock(FeatureBitset features)
    {
        testcase("IOU Close Refund Sponsored Lock");
        using namespace test::jtx;
        using namespace std::literals;

        if (!features[featureSponsor])
            return;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const sponsor = Account("sponsor");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // tesSUCCESS: the source of a sponsored channel deletes its line and
        // falls below its reserve; the destination's close re-creates the line
        // under the channel's sponsor, so no reserve is checked and the counts
        // of the source and the sponsor do not change.
        for (bool const prefunded : {false, true})
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            env.fund(XRP(5'000), alice, bob, sponsor, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            if (prefunded)
            {
                // The channel uses the only count the Sponsorship holds.
                env(sponsor::set(sponsor, 0, 1), sponsor::SponseeAcc(alice));
                env.close();
                env(paychan::create(alice, bob, usd(1), 100s, alice.pk()),
                    sponsor::As(sponsor, spfSponsorReserve));
            }
            else
            {
                env(paychan::create(alice, bob, usd(1), 100s, alice.pk()),
                    sponsor::As(sponsor, spfSponsorReserve),
                    Sig(sfSponsorSignature, sponsor));
            }
            env.close();
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));

            auto const remaining = [&]() -> std::optional<std::uint32_t> {
                auto const sle = env.le(keylet::sponsorship(sponsor, alice));
                if (!sle)
                    return std::nullopt;
                return sle->getFieldU32(sfRemainingOwnerCount);
            };
            if (prefunded)
                BEAST_EXPECT(remaining() == 0u);

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();
            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));

            // Leave alice below the reserve of the objects she counts.
            auto const target = env.current()->fees().accountReserve(ownerCount(env, alice), 1);
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env(noop(alice));
            env.close();
            BEAST_EXPECT(env.balance(alice) < target);

            auto const aliceOwners = ownerCount(env, alice);
            auto const aliceSponsored = sponsoredOwnerCount(env, alice);
            auto const sponsorSponsoring = sponsoringOwnerCount(env, sponsor);
            auto const remainingBefore = remaining();

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
            auto const line = env.le(trustLineKey);
            BEAST_EXPECT(line);
            if (line)
            {
                auto const& field = alice.id() < gw.id() ? sfLowSponsor : sfHighSponsor;
                BEAST_EXPECT(
                    line->isFieldPresent(field) && line->getAccountID(field) == sponsor.id());
            }
            BEAST_EXPECT(ownerCount(env, alice) == aliceOwners);
            BEAST_EXPECT(sponsoredOwnerCount(env, alice) == aliceSponsored);
            BEAST_EXPECT(sponsoringOwnerCount(env, sponsor) == sponsorSponsoring);
            BEAST_EXPECT(remaining() == remainingBefore);
        }
    }

    void
    testIOUClaimDisallowIncomingTrustline(FeatureBitset features)
    {
        testcase("IOU Claim Disallow Incoming Trustline");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        auto const trustLineKey = keylet::trustLine(bob.id(), gw.id(), usd.currency);

        // Sets up alice's channel to bob for 100 USD; bob trusts gw only when
        // bobLine is true, and gw disallows incoming lines when disallow is.
        auto const setup = [&](Env& env, bool bobLine, bool disallow) {
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            if (bobLine)
                env.trust(usd(10'000), bob);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env.close();
            if (disallow)
                env(fset(gw, asfDisallowIncomingTrustline));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(100), 100s, alice.pk()));
            env.close();
            return chan;
        };

        auto const claim = [&](Env& env, uint256 const& chan, TER expected) {
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(10));
            env(paychan::claim(bob, chan, usd(10), usd(10), Slice(sig), alice.pk()), Ter(expected));
            env.close();
        };

        // tecNO_LINE: bob claims, has no line, and gw disallows incoming lines
        {
            Env env{*this, features};
            auto const chan = setup(env, false, true);
            claim(env, chan, tecNO_LINE);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(0));
        }

        // tesSUCCESS: bob already has a line, so the flag does not apply
        {
            Env env{*this, features};
            auto const chan = setup(env, true, true);
            claim(env, chan, tesSUCCESS);
            BEAST_EXPECT(env.balance(bob, usd) == usd(10));
        }

        // tesSUCCESS: without the flag, bob's claim creates his line
        {
            Env env{*this, features};
            auto const chan = setup(env, false, false);
            claim(env, chan, tesSUCCESS);
            BEAST_EXPECT(env.current()->exists(trustLineKey));
            BEAST_EXPECT(env.balance(bob, usd) == usd(10));
        }
    }

    void
    testIOUCloseRefundAnySubmitter(FeatureBitset features)
    {
        testcase("IOU Close Refund Any Submitter");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // tesSUCCESS: a third party closes an expired channel whose source
        // deleted its line, and the refund re-creates the line
        {
            Env env{*this, features};
            env.fund(XRP(5'000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            auto const cancelAfter = env.now() + 100s;
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk(), cancelAfter));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();
            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));

            env.close(cancelAfter + 1s);
            env(paychan::claim(carol, chan), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
        }

        // tesSUCCESS: a third party closes an expired channel whose source
        // lowered its limit below the refund
        {
            Env env{*this, features};
            env.fund(XRP(5'000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            auto const cancelAfter = env.now() + 100s;
            env(paychan::create(alice, bob, usd(100), 100s, alice.pk(), cancelAfter));
            env.close();

            env.trust(usd(900), alice);
            env.close();

            env.close(cancelAfter + 1s);
            env(paychan::claim(carol, chan), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
        }

        // tesSUCCESS: once the destination can close the channel, nothing the
        // source does to its line blocks the destination's AccountDelete
        {
            Env env{*this, features};
            env.fund(XRP(5'000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));

            incLgrSeqForAccDel(env, bob);
            env(acctdelete(bob, carol), Fee(env.current()->fees().increment), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(!env.le(keylet::account(bob.id())));
        }

        // tesSUCCESS: the source's XRP is below the reserve the re-created
        // line needs; a refund does not check the reserve, so the
        // destination's close succeeds and the destination can delete its
        // account
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();
            BEAST_EXPECT(ownerCount(env, alice) == 1);

            // A payment leaves alice exactly the reserve for the channel; the
            // fee of a noop then takes her below it
            auto const target = env.current()->fees().accountReserve(1, 1);
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env(noop(alice));
            env.close();
            BEAST_EXPECT(env.balance(alice) == target - baseFee);

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
            BEAST_EXPECT(ownerCount(env, alice) == 1);

            incLgrSeqForAccDel(env, bob);
            env(acctdelete(bob, gw), Fee(env.current()->fees().increment));
            env.close();
            BEAST_EXPECT(!env.le(keylet::account(bob.id())));
        }

        // tesSUCCESS: a third party closes a channel the source marked to
        // expire with tfClose, after the source lowered its limit
        {
            Env env{*this, features};
            env.fund(XRP(5'000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env.close();

            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(100), settleDelay, alice.pk()));
            env.close();

            env(paychan::claim(alice, chan), Txflags(tfClose));
            env.close();
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            auto const slep = env.current()->read({ltPAYCHAN, chan});
            if (!BEAST_EXPECT(slep && slep->isFieldPresent(sfExpiration)))
                return;
            auto const expiration = slep->getFieldU32(sfExpiration);

            env.trust(usd(900), alice);
            env.close();

            env.close(NetClock::time_point{NetClock::duration{expiration}} + 1s);
            env(paychan::claim(carol, chan), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
        }

        // tesSUCCESS: under lsfRequireAuth, a source the issuer authorized
        // with a zero limit can delete its line; the refund re-creates it
        // authorized, so the destination's close succeeds
        {
            Env env{*this, features};
            auto const aliceUSD = alice["USD"];
            auto const bobUSD = bob["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfRequireAuth));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(trust(gw, aliceUSD(0)), Txflags(tfSetfAuth));
            env(trust(gw, bobUSD(0)), Txflags(tfSetfAuth));
            env.close();
            env(pay(gw, alice, usd(1)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()));
            env.close();

            env(trust(alice, usd(0)));
            env.close();
            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            auto const line = env.le(trustLineKey);
            if (!BEAST_EXPECT(line))
                return;
            BEAST_EXPECT(line->isFlag(alice.id() > gw.id() ? lsfLowAuth : lsfHighAuth));
            BEAST_EXPECT(isTesSuccess(requireAuth(*env.current(), usd.issue(), alice.id())));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
        }
    }

    void
    testIOUClaimClosePreclaim(FeatureBitset features)
    {
        testcase("IOU Claim Close Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tesSUCCESS: requireAuth set: the source re-created its line
        // unauthorized; the close refund authorizes it
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            auto const aliceUSD = alice["USD"];
            auto const bobUSD = bob["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfRequireAuth));
            env.close();
            env(trust(gw, aliceUSD(10'000)), Txflags(tfSetfAuth));
            env(trust(gw, bobUSD(10'000)), Txflags(tfSetfAuth));
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(gw, aliceUSD(0)), Txflags(tfSetfAuth));
            env(trust(alice, usd(0)));
            env.close();

            env.trust(usd(10'000), alice);
            env.close();

            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            auto const authFlag = alice.id() > gw.id() ? lsfLowAuth : lsfHighAuth;
            BEAST_EXPECT(!env.le(trustLineKey)->isFlag(authFlag));

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            // The refund landed on alice's line, which is now authorized
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
            BEAST_EXPECT(env.le(trustLineKey)->isFlag(authFlag));
            BEAST_EXPECT(isTesSuccess(requireAuth(*env.current(), usd.issue(), alice.id())));
        }

        // tesSUCCESS: the destination's close re-creates the source's deleted
        // line for the refund, as the source's own close does
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();

            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.current()->exists(trustLineKey));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
        }

        // tesSUCCESS: the destination's close refunds the source past the
        // limit the source lowered, as the source's own close does
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            auto const cancelAfter = env.now() + 100s;
            env(paychan::create(alice, bob, usd(100), 100s, alice.pk(), cancelAfter),
                Ter(tesSUCCESS));
            env.close();

            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(40));
            env(paychan::claim(bob, chan, usd(40), usd(40), Slice(sig), alice.pk()),
                Ter(tesSUCCESS));
            env.close();

            // The remainder of 60 on alice's 900 exceeds her new limit of 950
            env.trust(usd(950), alice);
            env.close();

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(960));
        }

        // tesSUCCESS: the source re-creates its deleted line at the close
        // refund with only the reserve the line itself needs
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk(), env.now() + 2s),
                Ter(tesSUCCESS));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();

            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));
            BEAST_EXPECT(ownerCount(env, alice) == 1);

            // After the close fee alice holds the reserve for one object, so
            // the re-created line fits only once the channel is released
            auto const target = env.current()->fees().accountReserve(1, 1) + baseFee;
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env.close();
            BEAST_EXPECT(env.balance(alice) == target);

            env(paychan::claim(alice, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.current()->exists(trustLineKey));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
            BEAST_EXPECT(ownerCount(env, alice) == 1);
        }

        // tesSUCCESS: the source closing its own channel needs the line's
        // reserve before the fee, as the claim and EscrowCancel do
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1), 100s, alice.pk(), env.now() + 2s),
                Ter(tesSUCCESS));
            env.close();

            env(pay(alice, gw, usd(9'999)));
            env(trust(alice, usd(0)));
            env.close();

            auto const trustLineKey = keylet::trustLine(alice.id(), gw.id(), usd.currency);
            BEAST_EXPECT(!env.current()->exists(trustLineKey));
            BEAST_EXPECT(ownerCount(env, alice) == 1);

            // Before the close fee alice holds exactly the reserve for one
            // object; the re-created line fits once the channel is released
            auto const target = env.current()->fees().accountReserve(1, 1);
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env.close();
            BEAST_EXPECT(env.balance(alice) == target);

            env(paychan::claim(alice, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.current()->exists(trustLineKey));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1));
            BEAST_EXPECT(ownerCount(env, alice) == 1);
        }

        // tesSUCCESS: a frozen source line does not block the close refund
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account{"gateway"};
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(9'000));

            env(trust(gw, usd(10'000), alice, tfSetFreeze));
            env.close();

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, usd) == usd(10'000));
        }
    }

    void
    testIOUBalances(FeatureBitset features)
    {
        testcase("IOU Balances");

        using namespace jtx;
        using namespace std::chrono;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        env.fund(XRP(5000), alice, bob, gw);
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(10'000), alice, bob);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env(pay(gw, bob, usd(5'000)));
        env.close();

        auto const outstandingUSD = usd(10'000);

        // Create & Claim (Dest) PayChan
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        {
            auto const preAliceUSD = env.balance(alice, usd);
            auto const preBobUSD = env.balance(bob, usd);
            env(paychan::create(alice, bob, usd(1'000), 1s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAliceUSD - usd(1'000));
            BEAST_EXPECT(env.balance(bob, usd) == preBobUSD);
            BEAST_EXPECT(issuerBalance(env, gw, usd) == outstandingUSD - usd(1'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(1'000));
        }
        {
            auto const preAliceUSD = env.balance(alice, usd);
            auto const preBobUSD = env.balance(bob, usd);
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), alice.pk()),
                Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAliceUSD);
            BEAST_EXPECT(env.balance(bob, usd) == preBobUSD + usd(1'000));
            BEAST_EXPECT(issuerBalance(env, gw, usd) == outstandingUSD);
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
        }

        // Create & Claim (Account) PayChan
        auto const chan2 = paychan::channel(alice, bob, env.seq(alice));
        {
            auto const preAliceUSD = env.balance(alice, usd);
            auto const preBobUSD = env.balance(bob, usd);
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAliceUSD - usd(1'000));
            BEAST_EXPECT(env.balance(bob, usd) == preBobUSD);
            BEAST_EXPECT(issuerBalance(env, gw, usd) == outstandingUSD - usd(1'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(1'000));
        }
        {
            auto const preAliceUSD = env.balance(alice, usd);
            auto const preBobUSD = env.balance(bob, usd);
            env(paychan::claim(alice, chan2, usd(1'000), usd(1'000)),
                Txflags(tfClose),
                Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAliceUSD);
            BEAST_EXPECT(env.balance(bob, usd) == preBobUSD + usd(1'000));
            BEAST_EXPECT(issuerBalance(env, gw, usd) == outstandingUSD);
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
        }
    }

    void
    testIOUMetaAndOwnership(FeatureBitset features)
    {
        using namespace jtx;
        using namespace std::chrono;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        {
            testcase("IOU Metadata to other");

            Env env{*this, features};
            env.fund(XRP(5000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob, carol);
            env.close();
            env(pay(gw, alice, usd(5000)));
            env(pay(gw, bob, usd(5000)));
            env(pay(gw, carol, usd(5000)));
            env.close();
            auto const aseq = env.seq(alice);
            auto const bseq = env.seq(bob);

            auto const pk = alice.pk();
            auto const pk2 = bob.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            BEAST_EXPECT(
                (*env.meta())[sfTransactionResult] == static_cast<std::uint8_t>(tesSUCCESS));
            env.close();
            env(paychan::create(bob, carol, usd(1'000), settleDelay, pk2));
            BEAST_EXPECT(
                (*env.meta())[sfTransactionResult] == static_cast<std::uint8_t>(tesSUCCESS));
            env.close();

            auto const ab =
                env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq)));
            BEAST_EXPECT(ab);

            auto const bc =
                env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq)));
            BEAST_EXPECT(bc);

            {
                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) != aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 3);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) != bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) != bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(cod.begin(), cod.end(), bc) != cod.end());

                auto const iod = ownerDirEntries(*env.current(), gw);
                BEAST_EXPECT(std::distance(iod.begin(), iod.end()) == 5);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), ab) != iod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), bc) != iod.end());
            }

            auto const chanAb = paychan::channel(alice, bob, aseq);
            env(paychan::claim(alice, chanAb, usd(1'000), usd(1'000)), Txflags(tfClose));
            {
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq))));
                BEAST_EXPECT(
                    env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq))));

                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) == aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) == bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) != bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 2);

                auto const iod = ownerDirEntries(*env.current(), gw);
                BEAST_EXPECT(std::distance(iod.begin(), iod.end()) == 4);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), ab) == iod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), bc) != iod.end());
            }

            env.close();
            auto const chanBc = paychan::channel(bob, carol, bseq);
            env(paychan::claim(bob, chanBc, usd(1'000), usd(1'000)), Txflags(tfClose));
            {
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq))));
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq))));

                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) == aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) == bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) == bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 1);

                auto const iod = ownerDirEntries(*env.current(), gw);
                BEAST_EXPECT(std::distance(iod.begin(), iod.end()) == 3);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), ab) == iod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), bc) == iod.end());
            }
        }

        {
            testcase("IOU Metadata to issuer");

            Env env{*this, features};
            env.fund(XRP(5000), alice, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, carol);
            env.close();
            env(pay(gw, alice, usd(5000)));
            env(pay(gw, carol, usd(5000)));
            env.close();
            auto const aseq = env.seq(alice);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, gw, usd(1'000), settleDelay, pk));

            BEAST_EXPECT(
                (*env.meta())[sfTransactionResult] == static_cast<std::uint8_t>(tesSUCCESS));
            env.close();
            env(paychan::create(gw, carol, usd(1'000), settleDelay, alice.pk()),
                Ter(tecNO_PERMISSION));
            env.close();

            auto const ag =
                env.le(keylet::payChannel(alice.id(), gw.id(), SeqProxy::rawSequence(aseq)));
            BEAST_EXPECT(ag);

            {
                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ag) != aod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 1);

                auto const iod = ownerDirEntries(*env.current(), gw);
                BEAST_EXPECT(std::distance(iod.begin(), iod.end()) == 3);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), ag) != iod.end());
            }

            auto const chanAg = paychan::channel(alice, gw, aseq);
            env(paychan::claim(alice, chanAg, usd(1'000), usd(1'000)), Txflags(tfClose));
            {
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(alice.id(), gw.id(), SeqProxy::rawSequence(aseq))));

                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ag) == aod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 1);

                auto const iod = ownerDirEntries(*env.current(), gw);
                BEAST_EXPECT(std::distance(iod.begin(), iod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(iod.begin(), iod.end(), ag) == iod.end());
            }
        }
    }

    void
    testIOURippleState(FeatureBitset features)
    {
        testcase("IOU RippleState");
        using namespace test::jtx;
        using namespace std::literals;

        struct TestAccountData
        {
            Account src;
            Account dst;
            Account gw;
            bool hasTrustline;
            bool negative;
        };

        std::array<TestAccountData, 8> const tests = {
            {
                // src > dst && src > issuer && dst no trustline
                {
                    .src = Account("alice2"),
                    .dst = Account("bob0"),
                    .gw = Account{"gw0"},
                    .hasTrustline = false,
                    .negative = true,
                },
                // src < dst && src < issuer && dst no trustline
                {
                    .src = Account("carol0"),
                    .dst = Account("dan1"),
                    .gw = Account{"gw1"},
                    .hasTrustline = false,
                    .negative = false,
                },
                // dst > src && dst > issuer && dst no trustline
                {
                    .src = Account("dan1"),
                    .dst = Account("alice2"),
                    .gw = Account{"gw0"},
                    .hasTrustline = false,
                    .negative = true,
                },
                // dst < src && dst < issuer && dst no trustline
                {
                    .src = Account("bob0"),
                    .dst = Account("carol0"),
                    .gw = Account{"gw1"},
                    .hasTrustline = false,
                    .negative = false,
                },
                // src > dst && src > issuer && dst has trustline
                {
                    .src = Account("alice2"),
                    .dst = Account("bob0"),
                    .gw = Account{"gw0"},
                    .hasTrustline = true,
                    .negative = true,
                },
                // src < dst && src < issuer && dst has trustline
                {
                    .src = Account("carol0"),
                    .dst = Account("dan1"),
                    .gw = Account{"gw1"},
                    .hasTrustline = true,
                    .negative = false,
                },
                // dst > src && dst > issuer && dst has trustline
                {
                    .src = Account("dan1"),
                    .dst = Account("alice2"),
                    .gw = Account{"gw0"},
                    .hasTrustline = true,
                    .negative = true,
                },
                // dst < src && dst < issuer && dst has trustline
                {
                    .src = Account("bob0"),
                    .dst = Account("carol0"),
                    .gw = Account{"gw1"},
                    .hasTrustline = true,
                    .negative = false,
                },
            },
        };

        for (auto const& t : tests)
        {
            Env env{*this, features};
            auto const usd = t.gw["USD"];
            env.fund(XRP(5000), t.src, t.dst, t.gw);
            env(fset(t.gw, asfAllowTrustLineLocking));
            env.close();

            if (t.hasTrustline)
            {
                env.trust(usd(100'000), t.src, t.dst);
            }
            else
            {
                env.trust(usd(100'000), t.src);
            }
            env.close();

            env(pay(t.gw, t.src, usd(10'000)));
            if (t.hasTrustline)
                env(pay(t.gw, t.dst, usd(10'000)));
            env.close();

            // src can create paychan
            auto const seq1 = env.seq(t.src);
            auto const delta = usd(1'000);
            auto const pk = t.src.pk();
            auto const settleDelay = 100s;
            env(paychan::create(t.src, t.dst, delta, settleDelay, pk));
            env.close();

            // dst can claim paychan
            auto const preSrc = env.balance(t.src, usd);
            auto const preDst = env.balance(t.dst, usd);

            auto const chan = paychan::channel(t.src, t.dst, seq1);
            auto const sig = paychan::signClaimAuth(pk, t.src.sk(), chan, delta);
            env(paychan::claim(t.dst, chan, delta, delta, Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(t.src, usd) == preSrc);
            BEAST_EXPECT(env.balance(t.dst, usd) == preDst + delta);
        }
    }

    void
    testIOUGateway(FeatureBitset features)
    {
        testcase("IOU Gateway");
        using namespace test::jtx;
        using namespace std::literals;

        // issuer is source
        {
            auto const gw = Account{"gateway"};
            auto const alice = Account{"alice"};
            Env env{*this, features};
            auto const usd = gw["USD"];
            env.fund(XRP(5000), alice, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.close();

            env(pay(gw, alice, usd(10'000)));
            env.close();

            // issuer cannot create paychan
            auto const pk = gw.pk();
            auto const settleDelay = 100s;
            env(paychan::create(gw, alice, usd(1'000), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }

        struct TestAccountData
        {
            Account src;
            Account dst;
            bool hasTrustline;
        };

        std::array<TestAccountData, 4> const gwDstTests = {
            {
                // src > dst && src > issuer && dst has trustline
                {.src = Account("alice2"), .dst = Account{"gw0"}, .hasTrustline = true},
                // src < dst && src < issuer && dst has trustline
                {.src = Account("carol0"), .dst = Account{"gw1"}, .hasTrustline = true},
                // dst > src && dst > issuer && dst has trustline
                {.src = Account("dan1"), .dst = Account{"gw0"}, .hasTrustline = true},
                // dst < src && dst < issuer && dst has trustline
                {.src = Account("bob0"), .dst = Account{"gw1"}, .hasTrustline = true},
            },
        };

        // issuer is destination
        for (auto const& t : gwDstTests)
        {
            Env env{*this, features};
            auto const usd = t.dst["USD"];
            env.fund(XRP(5000), t.dst, t.src);
            env(fset(t.dst, asfAllowTrustLineLocking));
            env.close();

            env.trust(usd(100'000), t.src);
            env.close();

            env(pay(t.dst, t.src, usd(10'000)));
            env.close();

            // issuer can receive paychan
            auto const seq1 = env.seq(t.src);
            auto const preSrc = env.balance(t.src, usd);
            auto const pk = t.src.pk();
            auto const settleDelay = 100s;
            env(paychan::create(t.src, t.dst, usd(1'000), settleDelay, pk));
            env.close();

            // issuer can claim paychan, no dest trustline
            auto const chan = paychan::channel(t.src, t.dst, seq1);
            auto const sig = paychan::signClaimAuth(pk, t.src.sk(), chan, usd(1'000));
            env(paychan::claim(t.dst, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();
            auto const preAmount = 10'000;
            BEAST_EXPECT(preSrc == usd(preAmount));
            auto const postAmount = 9000;
            BEAST_EXPECT(env.balance(t.src, usd) == usd(postAmount));
            BEAST_EXPECT(env.balance(t.dst, usd) == usd(0));
        }
    }

    void
    testIOUGatewayLocked(FeatureBitset features)
    {
        testcase("IOU Gateway Locked");
        using namespace test::jtx;
        using namespace std::literals;

        auto const gatewayLocked = [](Env& env, Account const& account) {
            json::Value params;
            params[jss::account] = account.human();
            return env.rpc("json", "gateway_balances", to_string(params))[jss::result];
        };

        // A channel of another issuer's token held by the account is not
        // part of the account's locked total.
        {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const issuer = Account{"issuer"};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            env.fund(XRP(5'000), gw, issuer, alice, bob);
            env(fset(issuer, asfAllowTrustLineLocking));
            env.close();
            env.trust(gw["USD"](10'000), alice);
            env.trust(issuer["USD"](10'000), gw, bob);
            env.close();
            env(pay(gw, alice, gw["USD"](1'000)));
            env(pay(issuer, gw, issuer["USD"](1'000)));
            env.close();

            env(paychan::create(gw, bob, issuer["USD"](500), 100s, gw.pk()), Ter(tesSUCCESS));
            env.close();

            auto const result = gatewayLocked(env, gw);
            BEAST_EXPECT(result[jss::obligations]["USD"] == "1000");
            BEAST_EXPECT(!result.isMember(jss::locked));
        }

        // A drained open channel adds no zero entry to the locked total.
        {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), gw, alice, bob);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(10), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();
            env(paychan::claim(alice, chan, usd(10), usd(10)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));

            BEAST_EXPECT(!gatewayLocked(env, gw).isMember(jss::locked));
        }

        // Locked channel remainders whose sum overflows STAmount report the
        // largest valid STAmount.
        {
            Env env{*this, features};
            auto const gw = Account{"gateway"};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const usd = gw["USD"];
            STAmount const maxUSD(usd, STAmount::kMaxValue, STAmount::kMaxOffset);
            env.fund(XRP(5'000), gw, alice, bob);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(maxUSD, alice, bob);
            env.close();
            env(pay(gw, alice, maxUSD));
            env(pay(gw, bob, maxUSD));
            env.close();

            env(paychan::create(alice, bob, maxUSD, 100s, alice.pk()), Ter(tesSUCCESS));
            env(paychan::create(bob, alice, maxUSD, 100s, bob.pk()), Ter(tesSUCCESS));
            env.close();

            auto const result = gatewayLocked(env, gw);
            BEAST_EXPECTS(
                result[jss::locked]["USD"] == maxUSD.getText(),
                result[jss::locked]["USD"].asString());
        }
    }

    void
    testIOULockedRate(FeatureBitset features)
    {
        testcase("IOU Locked Rate");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // test locked rate
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.25));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, usd);
            auto const seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // bob can claim paychan
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAlice - delta);
            BEAST_EXPECT(env.balance(bob, usd) == usd(10'100));
        }
        // test rate change - higher
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.25));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, usd);
            auto const seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // issuer changes rate higher
            env(rate(gw, 1.26));
            env.close();

            // bob can claim paychan - rate unchanged
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAlice - delta);
            BEAST_EXPECT(env.balance(bob, usd) == usd(10'100));
        }
        // test rate change - lower
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.25));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, usd);
            auto const seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // issuer changes rate lower
            env(rate(gw, 1.00));
            env.close();

            // bob can claim paychan - rate changed
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAlice - delta);
            BEAST_EXPECT(env.balance(bob, usd) == usd(10125));
        }

        // test claim/close doesn't charge rate
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.25));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, usd);
            auto const seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // issuer changes rate lower
            env(rate(gw, 1.00));
            env.close();

            // alice can close paychan - rate is not charged
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == preAlice);
            BEAST_EXPECT(env.balance(bob, usd) == usd(10000));
        }
    }

    void
    testIOUTransferRatePartialClaims(FeatureBitset features)
    {
        testcase("IOU Transfer Rate Partial Claims");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // Partial claim at high rate, rate drops, second claim at lower rate
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.25));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            auto const preBob = env.balance(bob, usd);
            auto const chan = paychan::channel(alice, bob, seq1);

            auto sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(500));
            env(paychan::claim(bob, chan, usd(500), usd(500), Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == preBob + usd(400));

            env(rate(gw, 1.0));
            env.close();

            sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(bob, usd) == preBob + usd(900));
        }

        // Create at parity, issuer raises rate, claim uses locked parity
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            env(rate(gw, 2.0));
            env.close();

            auto const preBob = env.balance(bob, usd);
            auto const chan = paychan::channel(alice, bob, seq1);

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(bob, usd) == preBob + usd(1'000));
        }
    }

    void
    testIOULimitAmount(FeatureBitset features)
    {
        testcase("IOU Limit");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // test LimitAmount
        {
            Env env{*this, features};
            env.fund(XRP(1'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(10'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(1'000)));
            env(pay(gw, bob, usd(1'000)));
            env.close();

            // alice can create paychan
            auto seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // bob can claim
            auto const preBobLimit = env.limit(bob, usd);
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();
            auto const postBobLimit = env.limit(bob, usd);
            // bobs limit is NOT changed
            BEAST_EXPECT(postBobLimit == preBobLimit);
        }
    }

    void
    testIOUTrustLineLimitClaim(FeatureBitset features)
    {
        testcase("IOU Trust Line Limit Claim");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // Claim that would exceed bob's trust line limit
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(500)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(200)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);

            // Bob claims 250 for self — succeeds (200 + 250 = 450 < 500)
            auto sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(250));
            env(paychan::claim(bob, chan, usd(250), usd(250), Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(450));

            // Bob claims past his limit — succeeds; the limit only protects
            // against unsolicited holdings and bob consents by submitting
            // the claim himself (450 + 350 > 500)
            sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(600));
            env(paychan::claim(bob, chan, usd(600), usd(600), Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(800));

            // Alice claiming on bob's behalf is blocked by bob's limit
            env(paychan::claim(alice, chan, usd(900), usd(900)),
                Txflags(tfClose),
                Ter(tecLIMIT_EXCEEDED));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(800));
        }
    }

    void
    testIOURequireAuth(FeatureBitset features)
    {
        testcase("IOU Require Auth");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        auto const aliceUSD = alice["USD"];
        auto const bobUSD = bob["USD"];

        Env env{*this, features};
        env.fund(XRP(1'000), alice, bob, gw);
        env(fset(gw, asfAllowTrustLineLocking));
        env(fset(gw, asfRequireAuth));
        env.close();
        env(trust(gw, aliceUSD(10'000)), Txflags(tfSetfAuth));
        env(trust(alice, usd(10'000)));
        env(trust(bob, usd(10'000)));
        env.close();
        env(pay(gw, alice, usd(1'000)));
        env.close();

        // alice cannot create paychan - fails without auth
        auto seq1 = env.seq(alice);
        auto const delta = usd(125);
        auto const pk = alice.pk();
        auto const settleDelay = 100s;
        env(paychan::create(alice, bob, delta, settleDelay, pk), Ter(tecNO_AUTH));
        env.close();

        // set auth on bob
        env(trust(gw, bobUSD(10'000)), Txflags(tfSetfAuth));
        env(trust(bob, usd(10'000)));
        env.close();
        env(pay(gw, bob, usd(1'000)));
        env.close();

        // alice can create paychan - bob has auth
        seq1 = env.seq(alice);
        env(paychan::create(alice, bob, delta, settleDelay, pk));
        env.close();

        // bob can claim
        auto const chan = paychan::channel(alice, bob, seq1);
        auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
        env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
        env.close();
    }

    void
    testIOUFreeze(FeatureBitset features)
    {
        testcase("IOU Freeze");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // test Global Freeze
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();
            env(fset(gw, asfGlobalFreeze));
            env.close();

            // setup transaction
            auto seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;

            // create paychan fails - frozen trustline
            env(paychan::create(alice, bob, delta, settleDelay, pk), Ter(tecFROZEN));
            env.close();

            // clear global freeze
            env(fclear(gw, asfGlobalFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set global freeze
            env(fset(gw, asfGlobalFreeze));
            env.close();

            // bob claim paychan success regardless of frozen assets
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            // clear global freeze
            env(fclear(gw, asfGlobalFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set global freeze
            env(fset(gw, asfGlobalFreeze));
            env.close();

            // alice close paychan success regardless of frozen assets
            auto const chan2 = paychan::channel(alice, bob, seq1);
            env(paychan::claim(alice, chan2, delta, delta), Txflags(tfClose));
            env.close();
        }

        // test Individual Freeze
        {
            // Env Setup
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // set freeze on alice trustline
            env(trust(gw, usd(10'000), alice, tfSetFreeze));
            env.close();

            // setup transaction
            auto seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;

            // create paychan fails - frozen trustline
            env(paychan::create(alice, bob, delta, settleDelay, pk), Ter(tecFROZEN));
            env.close();

            // clear freeze on alice trustline
            env(trust(gw, usd(10'000), alice, tfClearFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze));
            env.close();

            // bob claim paychan success regardless of frozen assets
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            // reset freeze on bob and alice trustline
            env(trust(gw, usd(10'000), alice, tfClearFreeze));
            env(trust(gw, usd(10'000), bob, tfClearFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze));
            env.close();

            // alice close paychan success regardless of frozen assets
            auto const chan2 = paychan::channel(alice, bob, seq1);
            env(paychan::claim(alice, chan2, delta, delta), Txflags(tfClose));
            env.close();
        }

        // test Deep Freeze
        {
            // Env Setup
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env(trust(alice, usd(100'000)));
            env(trust(bob, usd(100'000)));
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // set freeze on alice trustline
            env(trust(gw, usd(10'000), alice, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            // setup transaction
            auto seq1 = env.seq(alice);
            auto const delta = usd(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;

            // create paychan fails - frozen trustline
            env(paychan::create(alice, bob, delta, settleDelay, pk), Ter(tecFROZEN));
            env.close();

            // clear freeze on alice trustline
            env(trust(gw, usd(10'000), alice, tfClearFreeze | tfClearDeepFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            // bob claim paychan fails because of deep frozen assets
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk), Ter(tecFROZEN));
            env.close();

            // reset freeze on alice and bob trustline
            env(trust(gw, usd(10'000), alice, tfClearFreeze | tfClearDeepFreeze));
            env(trust(gw, usd(10'000), bob, tfClearFreeze | tfClearDeepFreeze));
            env.close();

            // create paychan success
            seq1 = env.seq(alice);
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            // set freeze on bob trustline
            env(trust(gw, usd(10'000), bob, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            // bob close paychan success regardless of deep frozen assets
            auto const chan2 = paychan::channel(alice, bob, seq1);
            env(paychan::claim(bob, chan2), Txflags(tfClose));
            env.close();
        }
    }

    void
    testIOUDeepFreezeAfterCreate(FeatureBitset features)
    {
        testcase("IOU Deep Freeze After Create");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // Create channel, deep freeze sender, bob claims (sender freeze
        // doesn't block claim since funds already locked)
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            // Deep freeze alice's trust line
            env(trust(gw, usd(100'000), alice, tfSetFreeze | tfSetDeepFreeze));
            env.close();

            // Bob claims - only dest freeze is checked, not sender
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const preBob = env.balance(bob, usd);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(500));
            env(paychan::claim(bob, chan, usd(500), usd(500), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(bob, usd) == preBob + usd(500));
        }
    }

    void
    testIOUAllowLockingClearedClaim(FeatureBitset features)
    {
        testcase("IOU Allow Locking Cleared Claim");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            env(fclear(gw, asfAllowTrustLineLocking));
            env.close();

            auto const preBob = env.balance(bob, usd);

            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(bob, usd) == preBob + usd(1'000));

            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }
    }

    void
    testIOUInsf(FeatureBitset features)
    {
        testcase("IOU Insufficient Funds");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        {
            // test tecPATH_PARTIAL
            // ie. has 10'000, paychan 1'000 then try to pay 10'000
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            // create paychan success
            auto const delta = usd(1'000);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();
            env(pay(alice, gw, usd(10'000)), Ter(tecPATH_PARTIAL));
        }
        {
            // test tecINSUFFICIENT_FUNDS
            // ie. has 10'000 paychan 1'000 then try to paychan 10'000
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const delta = usd(1'000);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, delta, settleDelay, pk));
            env.close();

            env(paychan::create(alice, bob, usd(10'000), settleDelay, pk),
                Ter(tecINSUFFICIENT_FUNDS));
            env.close();
        }
    }

    void
    testIOUMultiChannelDrain(FeatureBitset features)
    {
        testcase("IOU Multi Channel Drain");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, carol, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice, bob, carol);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, bob, usd(5'000)));
            env(pay(gw, carol, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(3'000), settleDelay, pk));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(2'000));

            auto const seq2 = env.seq(alice);
            env(paychan::create(alice, carol, usd(2'000), settleDelay, pk));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(0));

            env(paychan::create(alice, bob, usd(1), settleDelay, pk), Ter(tecINSUFFICIENT_FUNDS));
            env.close();

            auto const chan1 = paychan::channel(alice, bob, seq1);
            auto sig = paychan::signClaimAuth(pk, alice.sk(), chan1, usd(3'000));
            env(paychan::claim(bob, chan1, usd(3'000), usd(3'000), Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(8'000));

            auto const chan2 = paychan::channel(alice, carol, seq2);
            sig = paychan::signClaimAuth(pk, alice.sk(), chan2, usd(2'000));
            env(paychan::claim(carol, chan2, usd(2'000), usd(2'000), Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(carol, usd) == usd(7'000));
            BEAST_EXPECT(env.balance(alice, usd) == usd(0));
        }
    }

    void
    testIOUPrecisionLoss(FeatureBitset features)
    {
        testcase("IOU Precision Loss");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // test min create precision loss
        {
            Env env(*this, features);
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100000000000000000), alice);
            env.trust(usd(100000000000000000), bob);
            env.close();
            env(pay(gw, alice, usd(10000000000000000)));
            env(pay(gw, bob, usd(1)));
            env.close();

            // With a larger mantissa the amounts remain addable
            bool const largeMantissa = features[featureSingleAssetVault] ||
                features[featureLendingProtocol] || features[featureMPTokensV2];

            // alice cannot create paychan for 1/10 iou - precision loss
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, usd(1), settleDelay, pk),
                Ter(largeMantissa ? (TER)tesSUCCESS : (TER)tecPRECISION_LOSS));
            env.close();

            auto const seq1 = env.seq(alice);
            // alice can create paychan for 1'000 iou
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            // bob claim paychan success
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();
        }
    }

    void
    testIOULockPrecision(FeatureBitset features)
    {
        testcase("IOU Lock Precision");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // A lock must debit the source's trust line by exactly the locked
        // amount. 1e20 - 1'000'000'001 needs 20 digits, so the debit would
        // round to 1e9 while the channel records 1e9 + 1.
        Env env(*this, features);
        env.fund(XRP(10'000), alice, bob, gw);
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        STAmount const limit{usd.issue(), 1, 21};
        env.trust(limit, alice);
        env.trust(limit, bob);
        env.close();
        STAmount const start{usd.issue(), 1, 20};
        env(pay(gw, alice, start));
        env.close();

        STAmount const inexact{usd.issue(), 1'000'000'001};
        STAmount const exact{usd.issue(), 1'000'000'000};
        BEAST_EXPECT(canAdd(start, inexact));
        BEAST_EXPECT(!isExactDifference(start, inexact));

        auto const pk = alice.pk();
        auto const settleDelay = 100s;
        env(paychan::create(alice, bob, inexact, settleDelay, pk), Ter(tecPRECISION_LOSS));
        env.close();
        BEAST_EXPECT(env.balance(alice, usd) == start);

        // an exact lock is accepted and debits exactly the locked amount
        auto const seq = env.seq(alice);
        env(paychan::create(alice, bob, exact, settleDelay, pk));
        env.close();
        auto const chan = paychan::channel(alice, bob, seq);
        auto const afterCreate = env.balance(alice, usd);
        BEAST_EXPECT(afterCreate == start - exact);
        BEAST_EXPECT(isExactDifference(start, exact));

        // fund applies the same rule to the source's remaining balance
        BEAST_EXPECT(!isExactDifference(afterCreate, inexact));
        env(paychan::fund(alice, chan, inexact), Ter(tecPRECISION_LOSS));
        env.close();
        BEAST_EXPECT(env.balance(alice, usd) == afterCreate);
        BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == exact);

        env(paychan::fund(alice, chan, exact));
        env.close();
        BEAST_EXPECT(env.balance(alice, usd) == afterCreate - exact);
        BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == exact + exact);
    }

    void
    testIOUClawbackInteraction(FeatureBitset features)
    {
        testcase("IOU Clawback Interaction");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // Attempt to shelter funds from clawback by locking in channel
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(4'000));

            env(claw(gw, alice["USD"](1'000)));
            env.close();
            BEAST_EXPECT(env.balance(alice, usd) == usd(0));

            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(4'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(4'000));

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            // Alice recovered 4000 USD that survived the clawback
            BEAST_EXPECT(env.balance(alice, usd) == usd(4'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
        }

        // Clawback from dest with active channel (claim after clawback)
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env(pay(gw, bob, usd(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1'000), settleDelay, pk));
            env.close();

            env(claw(gw, bob["USD"](5'000)));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(0));

            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(bob, usd) == usd(1'000));
        }
    }

    void
    testMPTEnablement(FeatureBitset features)
    {
        testcase("MPT Enablement");

        using namespace jtx;
        using namespace std::chrono;

        for (bool const withTokenPaychan : {false, true})
        {
            auto const amend = withTokenPaychan ? features : features - featureTokenPaychan;
            Env env{*this, amend};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const openResult = withTokenPaychan ? Ter(tesSUCCESS) : Ter(temBAD_AMOUNT);
            auto const closeResult = withTokenPaychan ? Ter(tesSUCCESS) : Ter(tecNO_TARGET);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), openResult);
            env.close();
            env(paychan::fund(alice, chan, mpt(1'000)), openResult);
            env.close();
            env(paychan::claim(bob, chan), Txflags(tfClose), closeResult);
            env.close();
        }
    }

    void
    testMPTCreatePreflight(FeatureBitset features)
    {
        testcase("MPT Create Preflight");
        using namespace test::jtx;
        using namespace std::literals;

        for (bool const withMPT : {true, false})
        {
            auto const amend = withMPT ? features : features - featureMPTokensV1;
            Env env{*this, amend};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(1'000), alice, bob, gw);

            json::Value jv = paychan::create(alice, bob, XRP(1), 100s, alice.pk());
            jv.removeMember(jss::Amount);
            jv[jss::Amount][jss::mpt_issuance_id] =
                "00000004A407AF5856CCF3C42619DAA925813FC955C72983";
            jv[jss::Amount][jss::value] = "-1";

            auto const result = withMPT ? Ter(temBAD_AMOUNT) : Ter(temDISABLED);
            env(jv, result);
            env.close();
        }

        // temBAD_AMOUNT: amount < 0
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(-1), settleDelay, pk), Ter(temBAD_AMOUNT));
            env.close();
        }
    }

    void
    testMPTCreatePreclaim(FeatureBitset features)
    {
        testcase("MPT Create Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_PERMISSION: issuer is the same as the account
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = gw.pk();
            auto const settleDelay = 100s;
            env(paychan::create(gw, alice, mpt(1), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }

        // tecWRONG_ASSET: vault shares cannot be locked in a channel
        if (features[featureSingleAssetVault])
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), alice, bob, gw);
            env.close();
            auto const usd = gw["USD"];
            env.trust(usd(1'000), alice);
            env(pay(gw, alice, usd(1'000)));
            env.close();

            Vault const vault{env};
            auto [createTx, vaultKeylet] = vault.create({.owner = alice, .asset = usd});
            env(createTx);
            env.close();
            env(vault.deposit({.depositor = alice, .id = vaultKeylet.key, .amount = usd(200)}));
            env.close();

            auto const vaultSle = env.le(vaultKeylet);
            BEAST_EXPECT(vaultSle);
            if (vaultSle)
            {
                auto const shareID = vaultSle->at(sfShareMPTID);
                auto const holding = env.le(keylet::mptoken(shareID, alice));
                BEAST_EXPECT(holding && holding->at(sfMPTAmount) > 0);
                STAmount const shares{MPTIssue{shareID}, 1};

                env(paychan::create(alice, bob, shares, 100s, alice.pk()), Ter(tecWRONG_ASSET));
                env.close();
            }
        }

        // tecOBJECT_NOT_FOUND: mpt does not exist
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), alice, bob, gw);
            env.close();

            auto const mpt = xrpl::test::jtx::MPT(alice.name(), makeMptID(env.seq(alice), alice));
            json::Value jv = paychan::create(alice, bob, mpt(2), 100s, alice.pk());
            jv[jss::Amount][jss::mpt_issuance_id] =
                "00000004A407AF5856CCF3C42619DAA925813FC955C72983";
            env(jv, Ter(tecOBJECT_NOT_FOUND));
            env.close();
        }

        // tecNO_PERMISSION: tfMPTCanEscrow is not enabled
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(3), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }

        // tecOBJECT_NOT_FOUND: account does not have the mpt
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            auto const mpt = mptGw["MPT"];

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(4), settleDelay, pk), Ter(tecOBJECT_NOT_FOUND));
            env.close();
        }

        // tecNO_AUTH: requireAuth set: account not authorized
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            // unauthorize account
            mptGw.authorize({.account = gw, .holder = alice, .flags = tfMPTUnauthorize});

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(5), settleDelay, pk), Ter(tecNO_AUTH));
            env.close();
        }

        // tecNO_AUTH: requireAuth set: dest not authorized
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            mptGw.authorize({.account = bob});
            mptGw.authorize({.account = gw, .holder = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            // unauthorize dest
            mptGw.authorize({.account = gw, .holder = bob, .flags = tfMPTUnauthorize});

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(6), settleDelay, pk), Ter(tecNO_AUTH));
            env.close();
        }

        // tecLOCKED: issuer has locked the account
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            // lock account
            mptGw.set({.account = gw, .holder = alice, .flags = tfMPTLock});

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(7), settleDelay, pk), Ter(tecLOCKED));
            env.close();
        }

        // tecLOCKED: issuer has locked the dest
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            // lock dest
            mptGw.set({.account = gw, .holder = bob, .flags = tfMPTLock});

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(8), settleDelay, pk), Ter(tecLOCKED));
            env.close();
        }

        // tecNO_AUTH: mpt cannot be transferred
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(9), settleDelay, pk), Ter(tecNO_AUTH));
            env.close();
        }

        // tecINSUFFICIENT_FUNDS: spendable amount is zero
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, bob, mpt(10)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(11), settleDelay, pk), Ter(tecINSUFFICIENT_FUNDS));
            env.close();
        }

        // tecINSUFFICIENT_FUNDS: spendable amount is less than the amount
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10)));
            env(pay(gw, bob, mpt(10)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(11), settleDelay, pk), Ter(tecINSUFFICIENT_FUNDS));
            env.close();
        }
    }

    void
    testMPTFundPreflight(FeatureBitset features)
    {
        testcase("MPT Fund Preflight");
        using namespace test::jtx;
        using namespace std::literals;

        // temBAD_AMOUNT / temDISABLED: negative MPT amount, with and without
        // featureMPTokensV1
        for (bool const withMPT : {true, false})
        {
            auto const amend = withMPT ? features : features - featureMPTokensV1;
            Env env{*this, amend};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            env.fund(XRP(1'000), alice, bob);

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            json::Value jv = paychan::fund(alice, chan, XRP(1));
            jv.removeMember(jss::Amount);
            jv[jss::Amount][jss::mpt_issuance_id] =
                "00000004A407AF5856CCF3C42619DAA925813FC955C72983";
            jv[jss::Amount][jss::value] = "-1";

            auto const result = withMPT ? Ter(temBAD_AMOUNT) : Ter(temDISABLED);
            env(jv, result);
            env.close();
        }

        // temBAD_AMOUNT: amount <= 0
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::fund(alice, chan, mpt(0)), Ter(temBAD_AMOUNT));
            env(paychan::fund(alice, chan, mpt(-1)), Ter(temBAD_AMOUNT));
            env.close();
        }
    }

    void
    testMPTFundPreclaim(FeatureBitset features)
    {
        testcase("MPT Fund Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_ENTRY: channel does not exist
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::fund(alice, chan, mpt(100)), Ter(tecNO_ENTRY));
            env.close();

            // Nothing was locked
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(10'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
        }

        // tecWRONG_ASSET: funding must use the channel's asset
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(alice, chan, XRP(100)), Ter(tecWRONG_ASSET));
            env(paychan::fund(alice, chan, usd(100)), Ter(tecWRONG_ASSET));
            env.close();

            // The channel is unchanged and only the original lock remains
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(0));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(9'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
        }
    }

    void
    testMPTFundDoApply(FeatureBitset features)
    {
        testcase("MPT Fund Do Apply");
        using namespace test::jtx;
        using namespace std::literals;

        // tesSUCCESS: a token fund locks no XRP, so a source below its XRP
        // reserve after the fee may still fund
        {
            Env env{*this, features};
            auto const baseFee = env.current()->fees().base;
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            auto const target = env.current()->fees().accountReserve(ownerCount(env, alice), 1) +
                baseFee - drops(1);
            env(pay(alice, gw, env.balance(alice) - baseFee - target));
            env.close();
            BEAST_EXPECT(env.balance(alice) == target);

            env(paychan::fund(alice, chan, mpt(100)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'100));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(8'900));
        }

        // tecNO_PERMISSION: only the channel owner may fund
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(bob, chan, mpt(100)), Ter(tecNO_PERMISSION));
            env.close();

            // The channel is unchanged and bob's funds were not locked
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(0));
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(10'000));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
        }

        // expired channel: funding closes the channel and refunds the locked
        // tokens to the source
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk(), env.now() + 2s),
                Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(9'000));

            // Drain alice's balance to zero: the locked amount alone keeps her
            // MPToken from being deleted, so the refund lands in it rather
            // than creating one
            env(pay(alice, gw, mpt(9'000)));
            env.close();
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
            mptGw.authorize(
                {.account = alice, .flags = tfMPTUnauthorize, .err = tecHAS_OBLIGATIONS});
            BEAST_EXPECT(env.le(keylet::mptoken(mpt.mpt(), alice)));
            auto const ownerCountBefore = ownerCount(env, alice);

            // Passing the CancelAfter time closes the channel instead
            env.close();
            env(paychan::fund(alice, chan, mpt(100)), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.le(keylet::mptoken(mpt.mpt(), alice)));
            BEAST_EXPECT(ownerCount(env, alice) == ownerCountBefore - 1);
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
        }

        // tesSUCCESS: funding accumulates into the channel amount
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            env(paychan::fund(alice, chan, mpt(500)), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'500));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(8'500));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'500);
        }
    }

    void
    testMPTFundIssuerControls(FeatureBitset features)
    {
        testcase("MPT Fund Issuer Controls");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_AUTH: cannot fund after the issuer revokes authorization
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            mptGw.authorize({.account = bob});
            mptGw.authorize({.account = gw, .holder = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(100), settleDelay, pk));
            env.close();

            // unauthorize the source account
            mptGw.authorize({.account = gw, .holder = alice, .flags = tfMPTUnauthorize});

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, mpt(100)), Ter(tecNO_AUTH));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(100));

            // re-authorize the source, unauthorize the destination
            mptGw.authorize({.account = gw, .holder = alice});
            mptGw.authorize({.account = gw, .holder = bob, .flags = tfMPTUnauthorize});

            env(paychan::fund(alice, chan, mpt(100)), Ter(tecNO_AUTH));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(100));

            // funding works again once both parties are authorized
            mptGw.authorize({.account = gw, .holder = bob});
            env(paychan::fund(alice, chan, mpt(100)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(200));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 200);
        }

        // tecLOCKED: cannot fund while the source or destination is locked
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(100), settleDelay, pk));
            env.close();

            // lock the source account
            mptGw.set({.account = gw, .holder = alice, .flags = tfMPTLock});

            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::fund(alice, chan, mpt(100)), Ter(tecLOCKED));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(100));

            // unlock the source, lock the destination
            mptGw.set({.account = gw, .holder = alice, .flags = tfMPTUnlock});
            mptGw.set({.account = gw, .holder = bob, .flags = tfMPTLock});

            env(paychan::fund(alice, chan, mpt(100)), Ter(tecLOCKED));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(100));

            // funding works again once both parties are unlocked
            mptGw.set({.account = gw, .holder = bob, .flags = tfMPTUnlock});
            env(paychan::fund(alice, chan, mpt(100)), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(200));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 200);
        }

        // tecPRECISION_LOSS: the channel's sfAmount is never reduced by a
        // claim, so funding the same tokens back into a channel after they
        // have been claimed out and paid back to the source can carry
        // sfAmount past kMaxMpTokenAmount even though the source's live
        // balance is tiny. canAdd(chanAmt, amount) catches the overflow
        // before the source is debited, the same guard IOU funding uses.
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .maxAmt = kMaxMpTokenAmount,
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(kMaxMpTokenAmount)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(kMaxMpTokenAmount), settleDelay, pk));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);

            // alice, the channel owner, claims the whole channel out to bob;
            // this leaves the channel open with sfAmount still
            // kMaxMpTokenAmount (a claim never reduces it).
            env(paychan::claim(alice, chan, mpt(kMaxMpTokenAmount), mpt(kMaxMpTokenAmount)));
            env.close();
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(kMaxMpTokenAmount));

            // bob pays one token back to alice; the token supply never
            // exceeded kMaxMpTokenAmount, but the channel has already
            // recorded kMaxMpTokenAmount as funded once.
            env(pay(bob, alice, mpt(1)));
            env.close();

            env(paychan::fund(alice, chan, mpt(1)), Ter(tecPRECISION_LOSS));
            env.close();

            // neither the channel amount nor alice's balance changed
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(kMaxMpTokenAmount));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(1));
        }
    }

    void
    testMPTClaimPreflight(FeatureBitset features)
    {
        testcase("MPT Claim Preflight");
        using namespace test::jtx;
        using namespace std::literals;

        // temDISABLED: an MPT-denominated Balance is rejected before any
        // ledger lookup when featureMPTokensV1 is disabled. With the
        // amendment enabled, the same transaction clears preflight and
        // fails in preclaim instead, because the channel does not exist.
        for (bool const withMPT : {true, false})
        {
            auto const amend = withMPT ? features : features - featureMPTokensV1;
            Env env{*this, amend};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            env.fund(XRP(1'000), alice, bob);

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            json::Value jv = paychan::claim(alice, chan, XRP(1));
            jv.removeMember("Balance");
            jv["Balance"][jss::mpt_issuance_id] =
                "00000004A407AF5856CCF3C42619DAA925813FC955C72983";
            jv["Balance"][jss::value] = "1";

            auto const result = withMPT ? Ter(tecNO_TARGET) : Ter(temDISABLED);
            env(jv, result);
            env.close();
        }
    }

    void
    testMPTClaimPreclaim(FeatureBitset features)
    {
        testcase("MPT Claim Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_AUTH: requireAuth set: dest not authorized
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            mptGw.authorize({.account = bob});
            mptGw.authorize({.account = gw, .holder = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            // unauthorize dest
            mptGw.authorize({.account = gw, .holder = bob, .flags = tfMPTUnauthorize});

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(10));
            env(paychan::claim(bob, chan, mpt(10), mpt(10), Slice(sig), pk), Ter(tecNO_AUTH));
            env.close();
        }

        // tecLOCKED: issuer has locked the dest
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(8), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            // lock dest
            mptGw.set({.account = gw, .holder = bob, .flags = tfMPTLock});

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(8));
            env(paychan::claim(bob, chan, mpt(8), mpt(8), Slice(sig), pk), Ter(tecLOCKED));
            env.close();
        }

        // tecNO_TARGET / tecWRONG_ASSET: channel must exist and the claimed
        // balance and amount must use the channel's asset
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            auto const usd = gw["USD"];
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            // tecNO_TARGET: channel does not exist
            auto const noChan = paychan::channel(bob, alice, env.seq(bob));
            env(paychan::claim(alice, noChan, mpt(10), mpt(10)), Ter(tecNO_TARGET));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // tecWRONG_ASSET: claims must use the channel's asset
            env(paychan::claim(alice, chan, usd(10), usd(10)), Ter(tecWRONG_ASSET));
            env(paychan::claim(alice, chan, XRP(10), XRP(10)), Ter(tecWRONG_ASSET));

            // tecWRONG_ASSET: an Amount of a different asset is rejected
            // even without a Balance
            env(paychan::claim(bob, chan, std::nullopt, XRP(10)),
                Txflags(tfClose),
                Ter(tecWRONG_ASSET));
            env.close();

            // The channel is unchanged and the funds remain locked
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(0));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(9'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
        }
    }

    void
    testMPTClaimDoApply(FeatureBitset features)
    {
        testcase("MPT Claim Do Apply");
        using namespace test::jtx;
        using namespace std::literals;

        // tecINSUFFICIENT_RESERVE: insufficient reserve to create MPT
        {
            Env env{*this, features};
            auto const acctReserve = env.current()->fees().accountReserve(0, 1);
            auto const incReserve = env.current()->fees().increment;

            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(acctReserve + (incReserve - 1), bob);
            env.close();

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(10));
            env(paychan::claim(bob, chan, mpt(10), mpt(10), Slice(sig), pk),
                Ter(tecINSUFFICIENT_RESERVE));
            env.close();
        }

        // tesSUCCESS: bob submits; claim MPT created
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), bob);
            env.close();

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(10));
            env(paychan::claim(bob, chan, mpt(10), mpt(10), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();
        }

        // tecNO_PERMISSION: alice submits; claim MPT not created
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), bob);
            env.close();

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            env(paychan::claim(alice, chan, mpt(10), mpt(10)), Ter(tecNO_PERMISSION));
            env.close();
        }
    }

    void
    testMPTClaimClosePreclaim(FeatureBitset features)
    {
        testcase("MPT Claim Close Preclaim");
        using namespace test::jtx;
        using namespace std::literals;

        // tecNO_AUTH: requireAuth set: source not authorized for the close
        // refund
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            mptGw.authorize({.account = bob});
            mptGw.authorize({.account = gw, .holder = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();

            // unauthorize the source
            mptGw.authorize({.account = gw, .holder = alice, .flags = tfMPTUnauthorize});

            // bob cannot close; refunding alice requires authorization
            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tecNO_AUTH));
            env.close();

            // The channel survives and the funds remain locked
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(10));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(9'990));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 10);
        }

        // tesSUCCESS: a locked source does not block the close refund
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(5'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(9'000));

            mptGw.set({.account = gw, .holder = alice, .flags = tfMPTLock});

            env(paychan::claim(bob, chan), Txflags(tfClose), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(10'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
        }
    }

    void
    testMPTClaimAutoCreate(FeatureBitset features)
    {
        testcase("MPT Claim Auto Create");
        using namespace test::jtx;
        using namespace std::literals;

        // Claim auto-creates MPToken for receiver without authorize
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            BEAST_EXPECT(!env.le(keylet::mptoken(mpt.mpt(), bob)));

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(500));
            env(paychan::claim(bob, chan, mpt(500), mpt(500), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.le(keylet::mptoken(mpt.mpt(), bob)));
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(500));
        }

        // requireAuth blocks claim even with auto-create
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), bob);

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = gw, .holder = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), Ter(tecNO_AUTH));
            env.close();
        }
    }

    void
    testMPTBalances(FeatureBitset features)
    {
        testcase("MPT Balances");

        using namespace jtx;
        using namespace std::chrono;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account("gw");
        env.fund(XRP(5000), bob);

        MPTTester mptGw(env, gw, {.holders = {alice, carol}});
        mptGw.create(
            {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
        mptGw.authorize({.account = alice});
        mptGw.authorize({.account = carol});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(10'000)));
        env(pay(gw, carol, mpt(10'000)));
        env.close();

        auto const outstandingMPT = env.balance(gw, mpt);

        // Create & Claim (Dest) PayChan
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        {
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT);
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 1'000);
        }
        {
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const pk = alice.pk();
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(1'000));
            env(paychan::claim(bob, chan, mpt(1'000), mpt(1'000), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT);
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT + mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }

        // Create & Claim (Account) PayChan
        auto const chan2 = paychan::channel(alice, bob, env.seq(alice));
        {
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT);
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 1'000);
        }
        {
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            env(paychan::claim(alice, chan2, mpt(1'000), mpt(1'000)),
                Txflags(tfClose),
                Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT);
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT + mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }

        // Multiple PayChans
        {
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const preCarolMPT = env.balance(carol, mpt);
            auto const pk = alice.pk();
            auto const pk2 = carol.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            env(paychan::create(carol, bob, mpt(1'000), settleDelay, pk2), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT);
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(carol, mpt) == preCarolMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, carol, mpt) == 1'000);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 2'000);
        }

        // Max MPT Amount Issued (PayChan 1 MPT)
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(kMaxMpTokenAmount)));
            env.close();

            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const outstandingMPT = env.balance(gw, mpt);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1), settleDelay, pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT);
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 1);

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(1));
            env(paychan::claim(bob, chan, mpt(1), mpt(1), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(
                !env.le(keylet::mptoken(mpt.mpt(), alice))->isFieldPresent(sfLockedAmount));
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT + mpt(1));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
            BEAST_EXPECT(
                !env.le(keylet::mptokenIssuance(mpt.mpt()))->isFieldPresent(sfLockedAmount));
        }

        // Max MPT Amount Issued (PayChan Max MPT)
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(kMaxMpTokenAmount)));
            env.close();

            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preBobMPT = env.balance(bob, mpt);
            auto const outstandingMPT = env.balance(gw, mpt);

            // PayChan Max MPT - 10
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan1 = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(kMaxMpTokenAmount - 10), settleDelay, pk));
            env.close();

            // PayChan 10 MPT
            auto const chan2 = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(kMaxMpTokenAmount));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == kMaxMpTokenAmount);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT);
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == kMaxMpTokenAmount);

            auto const sig1 =
                paychan::signClaimAuth(pk, alice.sk(), chan1, mpt(kMaxMpTokenAmount - 10));
            env(paychan::claim(
                    bob,
                    chan1,
                    mpt(kMaxMpTokenAmount - 10),
                    mpt(kMaxMpTokenAmount - 10),
                    Slice(sig1),
                    pk),
                Ter(tesSUCCESS));
            env.close();

            auto const sig2 = paychan::signClaimAuth(pk, alice.sk(), chan2, mpt(10));
            env(paychan::claim(bob, chan2, mpt(10), mpt(10), Slice(sig2), pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(kMaxMpTokenAmount));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(env.balance(bob, mpt) == preBobMPT + mpt(kMaxMpTokenAmount));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == outstandingMPT);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }
    }

    void
    testMPTMetaAndOwnership(FeatureBitset features)
    {
        using namespace jtx;
        using namespace std::chrono;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const gw = Account{"gateway"};
        {
            testcase("MPT Metadata to other");

            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob, carol}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            mptGw.authorize({.account = carol});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env(pay(gw, carol, mpt(10'000)));
            env.close();
            auto const aseq = env.seq(alice);
            auto const bseq = env.seq(bob);

            auto const pk = alice.pk();
            auto const pk2 = bob.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk));
            BEAST_EXPECT(
                (*env.meta())[sfTransactionResult] == static_cast<std::uint8_t>(tesSUCCESS));
            env.close();
            env(paychan::create(bob, carol, mpt(1'000), settleDelay, pk2));
            BEAST_EXPECT(
                (*env.meta())[sfTransactionResult] == static_cast<std::uint8_t>(tesSUCCESS));
            env.close();

            auto const ab =
                env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq)));
            BEAST_EXPECT(ab);

            auto const bc =
                env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq)));
            BEAST_EXPECT(bc);

            {
                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) != aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 3);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) != bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) != bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(cod.begin(), cod.end(), bc) != cod.end());
            }

            auto const chanAb = paychan::channel(alice, bob, aseq);
            env(paychan::claim(alice, chanAb, mpt(1'000), mpt(1'000)), Txflags(tfClose));
            {
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq))));
                BEAST_EXPECT(
                    env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq))));

                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) == aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 2);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) == bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) != bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 2);
            }

            env.close();
            auto const chanBc = paychan::channel(bob, carol, bseq);
            env(paychan::claim(bob, chanBc, mpt(1'000), mpt(1'000)), Txflags(tfClose));
            {
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(alice.id(), bob.id(), SeqProxy::rawSequence(aseq))));
                BEAST_EXPECT(
                    !env.le(keylet::payChannel(bob.id(), carol.id(), SeqProxy::rawSequence(bseq))));

                auto const aod = ownerDirEntries(*env.current(), alice);
                BEAST_EXPECT(std::distance(aod.begin(), aod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(aod.begin(), aod.end(), ab) == aod.end());

                auto const bod = ownerDirEntries(*env.current(), bob);
                BEAST_EXPECT(std::distance(bod.begin(), bod.end()) == 1);
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), ab) == bod.end());
                // NOLINTNEXTLINE(modernize-use-ranges)
                BEAST_EXPECT(std::find(bod.begin(), bod.end(), bc) == bod.end());

                auto const cod = ownerDirEntries(*env.current(), carol);
                BEAST_EXPECT(std::distance(cod.begin(), cod.end()) == 1);
            }
        }
    }

    void
    testMPTGateway(FeatureBitset features)
    {
        testcase("MPT Gateway Balances");
        using namespace test::jtx;
        using namespace std::literals;

        // issuer is source
        {
            auto const gw = Account{"gateway"};
            auto const alice = Account{"alice"};
            Env env{*this, features};

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            // issuer cannot create paychan
            auto const pk = gw.pk();
            auto const settleDelay = 100s;
            env(paychan::create(gw, alice, mpt(1'000), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }

        // issuer is dest; alice w/ authorization
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            // issuer can be destination
            auto const preAliceMPT = env.balance(alice, mpt);
            auto const preOutstanding = env.balance(gw, mpt);
            auto const preEscrowed = issuerMPTEscrowed(env, mpt);
            BEAST_EXPECT(preOutstanding == mpt(-10'000));
            BEAST_EXPECT(preEscrowed == 0);

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, gw, env.seq(alice));
            env(paychan::create(alice, gw, mpt(1'000), settleDelay, pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'000);
            BEAST_EXPECT(env.balance(gw, mpt) == preOutstanding);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == preEscrowed + 1'000);

            // issuer (dest) can claim paychan
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(1'000));
            env(paychan::claim(gw, chan, mpt(1'000), mpt(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAliceMPT - mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == preOutstanding + mpt(1'000));
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == preEscrowed);
        }
    }

    void
    testMPTLockedRate(FeatureBitset features)
    {
        testcase("MPT Locked Rate");
        using namespace test::jtx;
        using namespace std::literals;

        // test locked rate: claim
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .transferFee = 25000,
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, mpt);
            auto const seq1 = env.seq(alice);
            auto const delta = mpt(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(125), settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // bob can claim paychan
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, delta);
            env(paychan::claim(bob, chan, delta, delta, Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAlice - delta);
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(10'100));
        }

        // test locked rate: close
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .transferFee = 25000,
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            // alice can create paychan w/ xfer rate
            auto const preAlice = env.balance(alice, mpt);
            auto const preBob = env.balance(bob, mpt);
            auto const seq1 = env.seq(alice);
            auto const delta = mpt(125);
            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(125), settleDelay, pk));
            env.close();
            auto const transferRate = paychan::rate(env, alice, bob, seq1);
            BEAST_EXPECT(transferRate.value == std::uint32_t(1'000'000'000 * 1.25));

            // bob can close paychan
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAlice);
            BEAST_EXPECT(env.balance(bob, mpt) == preBob);
        }
    }

    void
    testMPTRequireAuth(FeatureBitset features)
    {
        testcase("MPT Require Auth");
        using namespace test::jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account("gw");

        MPTTester mptGw(env, gw, {.holders = {alice, bob}});
        mptGw.create({
            .ownerCount = 1,
            .holderCount = 0,
            .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTRequireAuth,
        });
        mptGw.authorize({.account = alice});
        mptGw.authorize({.account = gw, .holder = alice});
        mptGw.authorize({.account = bob});
        mptGw.authorize({.account = gw, .holder = bob});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(10'000)));
        env.close();

        auto const pk = alice.pk();
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        // alice can create the channel - she is authorized
        env(paychan::create(alice, bob, mpt(100), 100s, pk), Ter(tesSUCCESS));
        env.close();

        // alice can fund the channel - she is authorized
        env(paychan::fund(alice, chan, mpt(25)), Ter(tesSUCCESS));
        env.close();

        // bob can claim - he is authorized
        auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(100));
        env(paychan::claim(bob, chan, mpt(100), mpt(100), Slice(sig), pk), Ter(tesSUCCESS));
        env.close();

        BEAST_EXPECT(env.balance(bob, mpt) == mpt(100));
        BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(125));
        BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(100));
        BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 25);
    }

    void
    testMPTLock(FeatureBitset features)
    {
        testcase("MPT Lock");
        using namespace test::jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account("gw");

        MPTTester mptGw(env, gw, {.holders = {alice, bob}});
        mptGw.create({
            .ownerCount = 1,
            .holderCount = 0,
            .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
        });
        mptGw.authorize({.account = alice});
        mptGw.authorize({.account = bob});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(10'000)));
        env(pay(gw, bob, mpt(10'000)));
        env.close();

        // alice create paychan
        auto const pk = alice.pk();
        auto const settleDelay = 100s;
        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, mpt(100), settleDelay, pk));
        env.close();

        // lock account & dest
        mptGw.set({.account = gw, .holder = alice, .flags = tfMPTLock});
        mptGw.set({.account = gw, .holder = bob, .flags = tfMPTLock});

        // bob cannot claim
        auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(100));
        env(paychan::claim(bob, chan, mpt(100), mpt(100), Slice(sig), pk), Ter(tecLOCKED));
        env.close();

        // bob can claim/close
        env(paychan::claim(bob, chan), Txflags(tfClose));
        env.close();
    }

    void
    testMPTFreezeClaimClose(FeatureBitset features)
    {
        testcase("MPT Freeze Claim Close");
        using namespace test::jtx;
        using namespace std::literals;

        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanLock,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk));
            env.close();

            auto const preAlice = env.balance(alice, mpt);

            mptGw.set({.account = gw, .holder = alice, .flags = tfMPTLock});

            auto const chan = paychan::channel(alice, bob, seq1);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(500));

            env(paychan::claim(bob, chan, mpt(500), mpt(500), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            mptGw.set({.account = gw, .holder = bob, .flags = tfMPTLock});

            auto const sig2 = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(1'000));
            env(paychan::claim(bob, chan, mpt(1'000), mpt(1'000), Slice(sig2), pk), Ter(tecLOCKED));
            env.close();

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == preAlice + mpt(500));
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
        }
    }

    void
    testMPTCanTransfer(FeatureBitset features)
    {
        testcase("MPT Can Transfer");
        using namespace test::jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account("gw");

        MPTTester mptGw(env, gw, {.holders = {alice, bob}});
        mptGw.create({.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow});
        mptGw.authorize({.account = alice});
        mptGw.authorize({.account = bob});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(10'000)));
        env(pay(gw, bob, mpt(10'000)));
        env.close();

        // alice cannot create paychan to non issuer
        auto const pk = alice.pk();
        auto const settleDelay = 100s;
        env(paychan::create(alice, bob, mpt(100), settleDelay, pk), Ter(tecNO_AUTH));
        env.close();

        // PayChan Create & Claim
        {
            // alice can create paychan to issuer
            auto const chan = paychan::channel(alice, gw, env.seq(alice));
            env(paychan::create(alice, gw, mpt(100), settleDelay, pk));
            env.close();

            // gw can claim
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(100));
            env(paychan::claim(gw, chan, mpt(100), mpt(100), Slice(sig), pk));
            env.close();
        }

        // PayChan Create & Close
        {
            // alice can create paychan to issuer
            auto const chan = paychan::channel(alice, gw, env.seq(alice));
            env(paychan::create(alice, gw, mpt(100), settleDelay, pk));
            env.close();

            // gw can claim/close
            env(paychan::claim(gw, chan), Txflags(tfClose));
            env.close();
        }
    }

    void
    testMPTCanEscrowRequired(FeatureBitset features)
    {
        testcase("MPT CanEscrow Required");
        using namespace test::jtx;
        using namespace std::literals;

        // Without canEscrow flag, channel creation fails
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk), Ter(tecNO_PERMISSION));
            env.close();
        }

        // With canEscrow flag, channel works and claim succeeds
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(1'000), settleDelay, pk));
            env.close();

            auto const chan = paychan::channel(alice, bob, seq1);
            auto const preBob = env.balance(bob, mpt);
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(1'000));
            env(paychan::claim(bob, chan, mpt(1'000), mpt(1'000), Slice(sig), pk));
            env.close();

            BEAST_EXPECT(env.balance(bob, mpt) == preBob + mpt(1'000));
        }
    }

    void
    testMPTDestroy(FeatureBitset features)
    {
        testcase("MPT Destroy");
        using namespace test::jtx;
        using namespace std::literals;

        // tecHAS_OBLIGATIONS: issuer cannot destroy issuance
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env(pay(gw, bob, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk));
            env.close();

            env(pay(alice, gw, mpt(10'000)), Ter(tecPATH_PARTIAL));
            env(pay(alice, gw, mpt(9'990)));
            env(pay(bob, gw, mpt(10'000)));
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 10);
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(0));
            BEAST_EXPECT(mptEscrowed(env, bob, mpt) == 0);
            BEAST_EXPECT(env.balance(gw, mpt) == mpt(-10));
            mptGw.authorize({.account = bob, .flags = tfMPTUnauthorize});
            mptGw.destroy({.id = mptGw.issuanceID(), .ownerCount = 1, .err = tecHAS_OBLIGATIONS});

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(10));
            env(paychan::claim(bob, chan, mpt(10), mpt(10), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            env(pay(bob, gw, mpt(10)));
            mptGw.destroy({.id = mptGw.issuanceID(), .ownerCount = 0});
        }

        // tecHAS_OBLIGATIONS: holder cannot destroy mptoken
        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(10'000), bob);
            env.close();

            MPTTester mptGw(env, gw, {.holders = {alice}});
            mptGw.create(
                {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), settleDelay, pk), Ter(tesSUCCESS));
            env.close();

            env(pay(alice, gw, mpt(9'990)));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 10);
            mptGw.authorize(
                {.account = alice, .flags = tfMPTUnauthorize, .err = tecHAS_OBLIGATIONS});

            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, mpt(10));
            env(paychan::claim(bob, chan, mpt(10), mpt(10), Slice(sig), pk), Ter(tesSUCCESS));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            mptGw.authorize({.account = alice, .flags = tfMPTUnauthorize});
            BEAST_EXPECT(!env.le(keylet::mptoken(mpt.mpt(), alice)));
        }
    }

    void
    testMPTClawbackInteraction(FeatureBitset features)
    {
        testcase("MPT Clawback Interaction");
        using namespace test::jtx;
        using namespace std::literals;

        {
            Env env{*this, features};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");

            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env(pay(gw, bob, mpt(5'000)));
            env.close();

            auto const pk = alice.pk();
            auto const settleDelay = 100s;
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, pk));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 4'000);

            mptGw.claw(gw, alice, 1'000);
            BEAST_EXPECT(env.balance(alice, mpt) == mpt(0));

            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 4'000);

            env(paychan::claim(bob, chan), Txflags(tfClose));
            env.close();

            BEAST_EXPECT(env.balance(alice, mpt) == mpt(4'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
        }
    }

    void
    testIOUChannelClawback(FeatureBitset features)
    {
        testcase("IOU Channel Clawback");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        auto const settleDelay = 100s;

        auto const setup = [&](Env& env) {
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            env.trust(usd(100'000), alice);
            env.trust(usd(100'000), bob);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();
        };

        // Amendment gating: without featureTokenPaychan the transaction type
        // is disabled (rejected before any channel lookup).
        {
            Env env{*this, features - featureTokenPaychan};
            env.fund(XRP(10'000), gw);
            env.close();
            auto const chan = paychan::channel(alice, bob, env.seq(gw));
            env(paychan::clawback(gw, chan), Ter(temDISABLED));
        }

        // A zero Channel is malformed (rejected before any channel lookup).
        {
            Env env{*this, features};
            env.fund(XRP(10'000), gw);
            env.close();
            env(paychan::clawback(gw, uint256{}), Ter(temMALFORMED));
        }

        // Full clawback of the unclaimed remainder deletes the channel; the
        // issuer's trust line is untouched (value already redeemed at lock).
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(4'000));

            // A non-issuer cannot claw.
            env(paychan::clawback(alice, chan), Ter(tecNO_PERMISSION));

            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
        }

        // A claim can drain a channel to sfBalance == sfAmount without
        // closing it. Clawback on that channel has nothing left to claw and
        // succeeds as a no-op rather than hitting the internal dead-channel
        // case.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(4'000));
            env(paychan::claim(bob, chan, usd(4'000), usd(4'000), Slice(sig), alice.pk()));
            env.close();
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));

            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(4'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(4'000));
        }

        // Partial clawback reduces the channel amount in place; a later claim
        // clamps to what remains.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            env(paychan::clawback(gw, chan, usd(1'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(3'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(3'000));

            // Over-claiming the reduced remainder fails.
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(4'000));
            env(paychan::claim(bob, chan, usd(4'000), usd(4'000), Slice(sig), alice.pk()),
                Ter(tecUNFUNDED_PAYMENT));

            // Claiming within the remainder succeeds.
            auto const sig2 = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(3'000));
            env(paychan::claim(bob, chan, usd(3'000), usd(3'000), Slice(sig2), alice.pk()));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(3'000));
        }

        // tecPRECISION_LOSS: a partial IOU claw whose difference rounds to a
        // different nonzero decrease is rejected and the channel is unchanged.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            env.trust(usd(100000000000000000), alice);
            env.trust(usd(100000000000000000), bob);
            env.close();
            env(pay(gw, alice, usd(10000000000000000)));
            env.close();
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(1234567890123456), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            // 1234567890123456 - 6000.25 needs 18 digits, so the difference
            // rounds under either mantissa size
            env(paychan::clawback(gw, chan, usd(6000.25)), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1234567890123456));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(1234567890123456));

            // an exact difference is accepted
            env(paychan::clawback(gw, chan, usd(6000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(1234567890117456));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(1234567890117456));
        }

        // tecPRECISION_LOSS: a dust claw the channel amount cannot register
        // is rejected. The difference rounds back to the old amount and adding
        // the dust to it gives the old amount again, so only subtracting the
        // difference from the old amount exposes the loss.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            STAmount const dust{usd.issue(), 15, -19};
            env(paychan::clawback(gw, chan, dust), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(4'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(4'000));
        }

        // tecPRECISION_LOSS: a partial claw whose difference check overflows
        // is rejected. With the channel at the largest IOU value, the
        // difference rounds half to even and adding the claw back rounds past
        // that value.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            STAmount const max{usd.issue(), STAmount::kMaxValue, STAmount::kMaxOffset};
            env.trust(max, alice);
            env.trust(max, bob);
            env.close();
            env(pay(gw, alice, max));
            env.close();
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, max, settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            env(paychan::clawback(gw, chan, STAmount{usd.issue(), 15, 79}), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == max);
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == max);
        }

        // tecPRECISION_LOSS: a partial claw whose remainder is not exact. At
        // the IOU exponent floor amount - balance and amount - claw are both
        // exact, but the new amount 1000000000000001e-96 minus the balance
        // 1000000000000000e-96 is 1e-96, which rounds to zero.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(fset(gw, asfAllowTrustLineClawback));
            env.close();
            STAmount const amount{usd.issue(), std::uint64_t{2000000000000001}, -96};
            STAmount const balance{usd.issue(), std::uint64_t{1000000000000000}, -96};
            env.trust(amount, alice, bob);
            env.close();
            env(pay(gw, alice, amount));
            env.close();
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, amount, settleDelay, alice.pk()));
            env.close();
            env(paychan::claim(alice, chan, balance, balance));
            env.close();
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == balance);

            env(paychan::clawback(gw, chan, balance), Ter(tecPRECISION_LOSS));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == amount);
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == balance);
        }

        // Clawback after a partial claim: only the unclaimed remainder is
        // taken and the destination's already-claimed balance is untouched.
        // This is also the regression test for the full-claw amount being set
        // to sfBalance directly (rather than chanAmt - lockedRemaining, which
        // rounds for IOUs).
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, usd(1'000));
            env(paychan::claim(bob, chan, usd(1'000), usd(1'000), Slice(sig), alice.pk()));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd) == usd(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == usd(1'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(3'000));

            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(bob, usd) == usd(1'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
        }

        // An Amount exceeding the remainder claws only the remainder.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::clawback(gw, chan, usd(10'000)));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
        }

        // A clawback Amount naming a different asset than the channel fails.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const eur = gw["EUR"];
            env(paychan::clawback(gw, chan, eur(100)), Ter(tecWRONG_ASSET));
        }

        // Clawback ignores the channel's timers: an expired channel is still
        // clawable, and the source is not refunded.
        {
            Env env{*this, features};
            setup(env);
            auto const seq1 = env.seq(alice);
            NetClock::time_point const cancelAfter = env.now() + 50s;
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk(), cancelAfter));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env.close(env.now() + 60s);
            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
        }

        // An XRP channel can never be clawed.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env.close();
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, XRP(1'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::clawback(gw, chan), Ter(tecNO_PERMISSION));
        }

        // A delegate the issuer granted PaymentChannelClawback claws with the
        // same effect as the issuer; one without the grant is refused.
        if (features[featurePermissionDelegationV1_1])
        {
            Env env{*this, features};
            setup(env);
            auto const dan = Account("dan");
            auto const eve = Account("eve");
            env.fund(XRP(10'000), dan, eve);
            env.close();
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            env(paychan::clawback(gw, chan, usd(1'000)),
                delegate::As(eve),
                Ter(terNO_DELEGATE_PERMISSION));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(4'000));

            env(delegate::set(gw, dan, {"PaymentChannelClawback"}));
            env.close();

            env(paychan::clawback(gw, chan, usd(1'000)), delegate::As(dan));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(3'000));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(3'000));

            env(paychan::clawback(gw, chan), delegate::As(dan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(issuerEscrowed(env, gw, usd) == usd(0));
            BEAST_EXPECT(env.balance(alice, usd) == usd(1'000));
        }

        // Clawback requires the issuer opt-in (lsfAllowTrustLineClawback).
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.close();
            env(pay(gw, alice, usd(5'000)));
            env.close();
            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, usd(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::clawback(gw, chan), Ter(tecNO_PERMISSION));
        }
    }

    void
    testMPTChannelClawback(FeatureBitset features)
    {
        testcase("MPT Channel Clawback");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account("gw");
        auto const settleDelay = 100s;

        // Full clawback: the three MPT accounting fields drop and the channel
        // is deleted.
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 4'000);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 4'000);

            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }

        // Partial clawback decrements each field by the clawed amount.
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            env(paychan::clawback(gw, chan, mpt(1'500)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(2'500));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 2'500);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 2'500);

            // A second clawback works on the reduced remainder.
            env(paychan::clawback(gw, chan, mpt(1'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(1'500));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 1'500);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 1'500);
        }

        // Clawback after a partial claim: only the unclaimed remainder is
        // taken; the three accounting fields drop by exactly that amount and
        // the destination's claimed balance is untouched.
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);

            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, mpt(1'000));
            env(paychan::claim(bob, chan, mpt(1'000), mpt(1'000), Slice(sig), alice.pk()));
            env.close();
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(1'000));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 3'000);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 3'000);

            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(env.balance(bob, mpt) == mpt(1'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }

        // A clawback Amount of the wrong asset is rejected.
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create(
                {.ownerCount = 1, .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            auto const usd = gw["USD"];
            env(paychan::clawback(gw, chan, usd(100)), Ter(tecWRONG_ASSET));
        }

        // Clawback waives the transfer fee: on a fee-bearing issuance the gross
        // locked amount is seized (no fee is deducted, and there is no overflow
        // path since divideRound is never called).
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .transferFee = 25'000,
                .ownerCount = 1,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer | tfMPTCanClawback,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 4'000);

            // Partial claw takes exactly the requested gross amount.
            env(paychan::clawback(gw, chan, mpt(1'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == mpt(3'000));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 3'000);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 3'000);

            // Full claw of the rest; no fee remains stranded on any field.
            env(paychan::clawback(gw, chan));
            env.close();
            BEAST_EXPECT(!paychan::channelExists(*env.current(), chan));
            BEAST_EXPECT(mptEscrowed(env, alice, mpt) == 0);
            BEAST_EXPECT(issuerMPTEscrowed(env, mpt) == 0);
        }

        // Without tfMPTCanClawback the issuer cannot claw.
        {
            Env env{*this, features};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({.ownerCount = 1, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(5'000)));
            env.close();

            auto const seq1 = env.seq(alice);
            env(paychan::create(alice, bob, mpt(4'000), settleDelay, alice.pk()));
            env.close();
            auto const chan = paychan::channel(alice, bob, seq1);
            env(paychan::clawback(gw, chan), Ter(tecNO_PERMISSION));
        }
    }

    void
    testIOUAuthVerifyRPC(FeatureBitset features)
    {
        testcase("IOU Auth/Verify RPC");
        using namespace jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        env.fund(XRP(5000), alice, bob, gw);
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(10'000), alice, bob);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env.close();

        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
        env.close();

        checkAuthVerifyRPC(env, alice, bob, chan, usd(10.5), gw["EUR"](10.5));
    }

    void
    testMPTAuthVerifyRPC(FeatureBitset features)
    {
        testcase("MPT Auth/Verify RPC");
        using namespace jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account("gw");
        MPTTester mptGw(env, gw, {.holders = {alice, bob}});
        mptGw.create(
            {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
        mptGw.authorize({.account = alice});
        mptGw.authorize({.account = bob});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(10'000)));
        env.close();

        auto const chan = paychan::channel(alice, bob, env.seq(alice));
        env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
        env.close();

        checkAuthVerifyRPC(env, alice, bob, chan, mpt(10), mpt(11));
    }

    void
    testFundAfterRateRaise(FeatureBitset features)
    {
        testcase("Fund After Issuer Rate Raise");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];

        // The channel keeps the rate stored at create: value added after the
        // issuer raises its TransferRate pays out at that rate.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env(pay(gw, bob, usd(10'000)));
            env.close();

            auto const pk = alice.pk();
            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, pk));
            env.close();

            env(rate(gw, 2.0));
            env.close();

            env(paychan::fund(alice, chan, usd(1'000)));
            env.close();
            STAmount const chanAmount = paychan::channelAmount(*env.current(), chan);
            BEAST_EXPECT(chanAmount == usd(2'000));

            // The value locked at parity pays out in full, the funded value
            // included.
            STAmount const preBob = env.balance(bob, usd).value();
            auto const sig = paychan::signClaimAuth(pk, alice.sk(), chan, chanAmount);
            env(paychan::claim(bob, chan, chanAmount, chanAmount, Slice(sig), pk));
            env.close();
            BEAST_EXPECT(env.balance(bob, usd).value() - preBob == usd(2'000));
        }

        // A rate lowered since the channel was created does not block funding.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env(rate(gw, 1.5));
            env.close();
            env.trust(usd(100'000), alice, bob);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()));
            env.close();

            env(rate(gw, 1.2));
            env.close();

            env(paychan::fund(alice, chan, usd(1'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(2'000));
        }

        // A channel to the issuer pays no fee, so a raised rate does not block
        // funding it.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, gw);
            env(fset(gw, asfAllowTrustLineLocking));
            env.close();
            env.trust(usd(100'000), alice);
            env.close();
            env(pay(gw, alice, usd(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, gw, env.seq(alice));
            env(paychan::create(alice, gw, usd(1'000), 100s, alice.pk()));
            env.close();

            env(rate(gw, 2.0));
            env.close();

            env(paychan::fund(alice, chan, usd(1'000)));
            env.close();
            BEAST_EXPECT(paychan::channelAmount(*env.current(), chan) == usd(2'000));
        }

        // The same for an MPT whose TransferFee was raised.
        {
            Env env{*this, features};
            env.fund(XRP(10'000), alice, bob, gw);
            env.close();
            MPTTester mptGw({
                .env = env,
                .issuer = gw,
                .holders = {alice, bob},
                .flags = tfMPTCanEscrow | tfMPTCanTransfer,
            });
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(1'000), 100s, alice.pk()));
            env.close();

            mptGw.set({.account = gw, .transferFee = 10'000});
            env.close();

            env(paychan::fund(alice, chan, mpt(1'000)));
            env.close();
            STAmount const chanAmount = paychan::channelAmount(*env.current(), chan);
            BEAST_EXPECT(chanAmount == mpt(2'000));

            STAmount const preBob = env.balance(bob, mpt).value();
            auto const sig = paychan::signClaimAuth(alice.pk(), alice.sk(), chan, chanAmount);
            env(paychan::claim(bob, chan, chanAmount, chanAmount, Slice(sig), alice.pk()));
            env.close();
            BEAST_EXPECT(env.balance(bob, mpt).value() - preBob == mpt(2'000));
        }
    }

    void
    testMPTClaimSplitDeliversSame(FeatureBitset features)
    {
        testcase("MPT Claim Split Delivers Same");
        using namespace test::jtx;
        using namespace std::literals;

        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const gw = Account{"gateway"};

        // Creates alice's channel to bob for 10 MPT with the given transfer
        // fee, then has alice make each claim in steps. Each step is the
        // claim size and the amount bob must receive for it. At the end the
        // channel balance is 10, the issuance's locked amount fell by 10 and
        // its outstanding amount fell by the fee.
        struct Step
        {
            std::int64_t claim;
            std::int64_t bobReceives;
            std::optional<std::uint16_t> newTransferFee = std::nullopt;
        };
        auto const run = [&](FeatureBitset feats,
                             std::uint16_t transferFee,
                             std::vector<Step> const& steps) {
            Env env{*this, feats};
            MPTTester mptGw(env, gw, {.holders = {alice, bob}});
            mptGw.create({
                .transferFee = transferFee,
                .ownerCount = 1,
                .holderCount = 0,
                .flags = tfMPTCanEscrow | tfMPTCanTransfer,
            });
            mptGw.authorize({.account = alice});
            mptGw.authorize({.account = bob});
            auto const mpt = mptGw["MPT"];
            env(pay(gw, alice, mpt(10'000)));
            env.close();

            auto const chan = paychan::channel(alice, bob, env.seq(alice));
            env(paychan::create(alice, bob, mpt(10), 100s, alice.pk()));
            env.close();

            auto const issuance = keylet::mptokenIssuance(mpt.mpt());
            auto const preOutstanding = env.le(issuance)->at(sfOutstandingAmount);
            auto const preLocked = env.le(issuance)->at(~sfLockedAmount).value_or(0);
            auto const preBob = env.balance(bob, mpt);

            std::int64_t claimed = 0;
            std::int64_t delivered = 0;
            for (auto const& step : steps)
            {
                if (step.newTransferFee)
                {
                    mptGw.set({.account = gw, .transferFee = *step.newTransferFee});
                    env.close();
                }
                claimed += step.claim;
                delivered += step.bobReceives;
                auto const before = env.balance(bob, mpt);
                env(paychan::claim(alice, chan, mpt(claimed), mpt(claimed)));
                env.close();
                BEAST_EXPECTS(
                    env.balance(bob, mpt) - before == mpt(step.bobReceives),
                    to_string((env.balance(bob, mpt) - before).getJson()));
            }

            BEAST_EXPECT(env.balance(bob, mpt) - preBob == mpt(delivered));
            BEAST_EXPECT(paychan::channelBalance(*env.current(), chan) == mpt(claimed));
            auto const lockedFall = static_cast<std::int64_t>(
                preLocked - env.le(issuance)->at(~sfLockedAmount).value_or(0));
            BEAST_EXPECTS(lockedFall == claimed, std::to_string(lockedFall));
            auto const outstandingFall = static_cast<std::int64_t>(
                preOutstanding - env.le(issuance)->at(sfOutstandingAmount));
            BEAST_EXPECTS(outstandingFall == claimed - delivered, std::to_string(outstandingFall));
        };

        // With a 25% fee, 10 MPT delivers 8 however alice splits the claims.
        // Without a fee each claim delivers its full amount.
        auto const runSplits = [&](FeatureBitset feats) {
            run(feats, 25'000, {{10, 8}});
            run(feats, 25'000, {{2, 1}, {2, 2}, {2, 1}, {2, 2}, {2, 2}});
            run(feats,
                25'000,
                {{1, 0}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 0}, {1, 1}, {1, 1}, {1, 1}, {1, 1}});
            run(feats, 0, {{1, 1}, {9, 9}});
        };
        runSplits(features);
        runSplits(features - fixCleanup3_4_0);

        // The issuer lowers the fee from 25% to 10% after a claim of 3. The
        // first claim delivers floor(3 / 1.25) = 2. The second delivers
        // floor(10 / 1.1) - floor(3 / 1.1) = 9 - 2 = 7. The total, 9, is
        // within 1 unit of the exact 3 / 1.25 + 7 / 1.1 = 8.76.
        run(features, 25'000, {{3, 2}, {7, 7, 10'000}});
    }

    void
    testClaimAuthorizationSerialization()
    {
        testcase("Claim Authorization Serialization");
        using namespace jtx;

        auto const gw = Account("gw");
        UInt256 const chan{7};

        Serializer prefix;
        prefix.add32(HashPrefix::PaymentChannelClaim);
        prefix.addBitString(chan);

        // XRP: the prefix, the channel and the drops as a 64-bit integer
        {
            Serializer msg;
            serializePayChanAuthorization(msg, chan, XRP(10).value());
            Serializer expected;
            expected.addRaw(prefix);
            expected.add64(std::uint64_t{10'000'000});
            BEAST_EXPECT(msg.getData() == expected.getData());
        }

        // IOU: the prefix, the channel and the Amount field serialization
        {
            STAmount const amt = gw["USD"](10.5).value();
            Serializer msg;
            serializePayChanAuthorization(msg, chan, amt);
            Serializer expected = prefix;
            amt.add(expected);
            BEAST_EXPECT(msg.getData() == expected.getData());
            BEAST_EXPECT(msg.getDataLength() == 4 + 32 + 8 + 20 + 20);
        }

        // MPT: the prefix, the channel and the Amount field serialization;
        // the MPTokenIssuanceID already names the issuer, so none follows
        {
            STAmount const amt{MPTIssue{makeMptID(1, gw.id())}, 10};
            Serializer msg;
            serializePayChanAuthorization(msg, chan, amt);
            Serializer expected = prefix;
            amt.add(expected);
            BEAST_EXPECT(msg.getData() == expected.getData());
            BEAST_EXPECT(msg.getDataLength() == 4 + 32 + 1 + 8 + 24);
            BEAST_EXPECT(
                msg.getData()[36] ==
                static_cast<unsigned char>((STAmount::kMpToken | STAmount::kPositive) >> 56));
        }
    }

    void
    testIOUWithFeats(FeatureBitset features)
    {
        testIOUEnablement(features);
        testIOUAllowLockingFlag(features);
        testIOUCreatePreflight(features);
        testIOUCreatePreclaim(features);
        testIOUFundPreflight(features);
        testIOUFundPreclaim(features);
        testIOUFundDoApply(features);
        testIOUFundAfterFreeze(features);
        testIOUFundIssuerControls(features);
        testIOUClaimPreclaim(features);
        testIOUClaimDoApply(features);
        testIOUClaimClosePreclaim(features);
        testIOUCloseRefundAnySubmitter(features);
        testIOUCloseRefundSponsoredLock(features);
        testIOUClaimDisallowIncomingTrustline(features);
        testIOUBalances(features);
        testIOUMetaAndOwnership(features);
        testIOURippleState(features);
        testIOUGateway(features);
        testIOUGatewayLocked(features);
        testIOULockedRate(features);
        testIOUTransferRatePartialClaims(features);
        testIOULimitAmount(features);
        testIOUTrustLineLimitClaim(features);
        testIOURequireAuth(features);
        testIOUFreeze(features);
        testIOUDeepFreezeAfterCreate(features);
        testIOUAllowLockingClearedClaim(features);
        testIOUInsf(features);
        testIOUMultiChannelDrain(features);
        testIOUPrecisionLoss(features);
        testIOULockPrecision(features);
        testIOUClawbackInteraction(features);
        testIOUChannelClawback(features);
        testIOUAuthVerifyRPC(features);
    }

    void
    testMPTWithFeats(FeatureBitset features)
    {
        testMPTEnablement(features);
        testMPTCreatePreflight(features);
        testMPTCreatePreclaim(features);
        testMPTFundPreflight(features);
        testMPTFundPreclaim(features);
        testMPTFundDoApply(features);
        testMPTFundIssuerControls(features);
        testMPTClaimPreflight(features);
        testMPTClaimPreclaim(features);
        testMPTClaimDoApply(features);
        testMPTClaimClosePreclaim(features);
        testMPTClaimAutoCreate(features);
        testMPTBalances(features);
        testMPTMetaAndOwnership(features);
        testMPTGateway(features);
        testMPTLockedRate(features);
        testMPTRequireAuth(features);
        testMPTLock(features);
        testMPTFreezeClaimClose(features);
        testMPTCanTransfer(features);
        testMPTCanEscrowRequired(features);
        testMPTDestroy(features);
        testMPTClawbackInteraction(features);
        testMPTChannelClawback(features);
        testMPTAuthVerifyRPC(features);
    }

public:
    void
    testTokenFixesRequired(FeatureBitset features)
    {
        testcase("Token channels require fixCleanup3_2_0 and fixTokenEscrowV1");
        using namespace test::jtx;
        using namespace std::literals;

        for (uint256 const& fix : {fixCleanup3_2_0, fixTokenEscrowV1})
        {
            Env env{*this, features - fix};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(1'000), alice, bob, gw);
            env.close();

            STAmount const iou = gw["USD"](10);
            STAmount const mpt{MPTIssue{makeMptID(1, gw.id())}, 10};
            auto const chan = paychan::channel(alice, bob, 1);

            for (STAmount const& amount : {iou, mpt})
            {
                env(paychan::create(alice, bob, amount, 100s, alice.pk()), Ter(temDISABLED));
                env(paychan::fund(alice, chan, amount), Ter(temDISABLED));
                env(paychan::claim(bob, chan, amount, amount), Ter(temDISABLED));
                env(paychan::clawback(gw, chan, amount), Ter(temDISABLED));
            }
            env(paychan::clawback(gw, chan), Ter(temDISABLED));

            env(paychan::create(alice, bob, XRP(10), 100s, alice.pk()), Ter(tesSUCCESS));
            env.close();
        }

        // An MPT clawback Amount requires MPTokensV1.
        {
            Env env{*this, features - featureMPTokensV1};
            auto const alice = Account("alice");
            auto const bob = Account("bob");
            auto const gw = Account("gw");
            env.fund(XRP(1'000), alice, bob, gw);
            env.close();

            STAmount const mpt{MPTIssue{makeMptID(1, gw.id())}, 10};
            env(paychan::clawback(gw, paychan::channel(alice, bob, 1), mpt), Ter(temDISABLED));
        }
    }

    void
    testAccountChannelsAmounts(FeatureBitset features)
    {
        testcase("account_channels token amounts");
        using namespace test::jtx;
        using namespace std::literals;

        Env env{*this, features};
        auto const alice = Account("alice");
        auto const bob = Account("bob");
        auto const carol = Account("carol");
        auto const dave = Account("dave");
        auto const gw = Account{"gateway"};
        auto const usd = gw["USD"];
        MPTTester mptGw(env, gw, {.holders = {alice}});
        mptGw.create(
            {.ownerCount = 1, .holderCount = 0, .flags = tfMPTCanEscrow | tfMPTCanTransfer});
        mptGw.authorize({.account = alice});
        auto const mpt = mptGw["MPT"];
        env(pay(gw, alice, mpt(5'000)));
        env.fund(XRP(5'000), bob, carol, dave);
        env(fset(gw, asfAllowTrustLineLocking));
        env.close();
        env.trust(usd(10'000), alice);
        env.close();
        env(pay(gw, alice, usd(5'000)));
        env.close();

        env(paychan::create(alice, bob, usd(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
        env(paychan::create(alice, carol, mpt(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
        env(paychan::create(alice, dave, XRP(1'000), 100s, alice.pk()), Ter(tesSUCCESS));
        env.close();

        auto const channelOf = [&](Account const& dst) {
            auto const r = env.rpc("account_channels", alice.human(), dst.human())[jss::result];
            return r[jss::channels][0u];
        };

        // Reads a member of an amount object; an amount that is not an object
        // reads as null.
        auto const field = [](json::Value const& amount, char const* key) {
            return amount.isObject() ? amount[key] : json::Value{};
        };

        auto const iouChan = channelOf(bob);
        BEAST_EXPECT(field(iouChan[jss::amount], jss::currency) == "USD");
        BEAST_EXPECT(field(iouChan[jss::amount], jss::issuer) == gw.human());
        BEAST_EXPECT(field(iouChan[jss::amount], jss::value) == "1000");
        BEAST_EXPECT(field(iouChan[jss::balance], jss::currency) == "USD");
        BEAST_EXPECT(field(iouChan[jss::balance], jss::value) == "0");

        auto const mptID = to_string(mpt.issuanceID);
        auto const mptChan = channelOf(carol);
        BEAST_EXPECT(field(mptChan[jss::amount], jss::mpt_issuance_id) == mptID);
        BEAST_EXPECT(field(mptChan[jss::amount], jss::value) == "1000");
        BEAST_EXPECT(field(mptChan[jss::balance], jss::mpt_issuance_id) == mptID);
        BEAST_EXPECT(field(mptChan[jss::balance], jss::value) == "0");

        auto const xrpChan = channelOf(dave);
        BEAST_EXPECT(xrpChan[jss::amount] == "1000000000");
        BEAST_EXPECT(xrpChan[jss::balance] == "0");
    }

    void
    run() override
    {
        using namespace test::jtx;
        testClaimAuthorizationSerialization();
        testTokenFixesRequired(testableAmendments());
        testAccountChannelsAmounts(testableAmendments());
        testFundAfterRateRaise(testableAmendments());
        testMPTClaimSplitDeliversSame(testableAmendments());

        FeatureBitset const all{testableAmendments()};
        for (FeatureBitset const& feats :
             {all - featureSingleAssetVault - featureLendingProtocol - featureMPTokensV2, all})
        {
            testIOUWithFeats(feats);
            testMPTWithFeats(feats);
        }
    }
};

BEAST_DEFINE_TESTSUITE(PayChanToken, app, xrpl);
}  // namespace xrpl::test
