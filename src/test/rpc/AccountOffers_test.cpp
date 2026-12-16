
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/offer.h>
#include <test/jtx/owners.h>  // IWYU pragma: keep
#include <test/jtx/pay.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/jss.h>

#include <algorithm>
#include <vector>

namespace xrpl::test {

class AccountOffers_test : public beast::unit_test::Suite
{
public:
    // test helper
    static bool
    checkMarker(json::Value const& val)
    {
        return val.isMember(jss::marker) && val[jss::marker].isString() &&
            !val[jss::marker].asString().empty();
    }

    void
    testNonAdminMinLimit()
    {
        testcase("Non-Admin Min Limit");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};
        Account const gw("G1");
        auto const usdGw = gw["USD"];
        Account const bob("bob");
        auto const usdBob = bob["USD"];

        env.fund(XRP(10000), gw, bob);
        env.trust(usdGw(1000), bob);

        // this is to provide some USD from gw in the
        // bob account so that it can rightly
        // make offers that give those USDs
        env(pay(gw, bob, usdGw(10)));
        unsigned const offerCount = 12u;
        for (auto i = 0u; i < offerCount; i++)
        {
            json::Value jvo = offer(bob, XRP(100 + i), usdGw(1));
            jvo[sfExpiration.fieldName] = 10000000u;
            env(jvo);
        }

        // make non-limited RPC call
        auto const jroNl = env.rpc("account_offers", bob.human())[jss::result][jss::offers];
        BEAST_EXPECT(checkArraySize(jroNl, offerCount));

        // now make a low-limit query, should get "corrected"
        // to a min of 10 results with a marker set since there
        // are more than 10 total
        json::Value jvParams;
        jvParams[jss::account] = bob.human();
        jvParams[jss::limit] = 1u;
        auto const jrrL = env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
        auto const& jroL = jrrL[jss::offers];
        BEAST_EXPECT(checkMarker(jrrL));
        // 9u is the expected size, since one account object is a trustline
        BEAST_EXPECT(checkArraySize(jroL, 9u));
    }

    void
    testSequential(bool asAdmin)
    {
        testcase(std::string("Sequential - ") + (asAdmin ? "admin" : "non-admin"));

        using namespace jtx;
        Env env{*this, asAdmin ? envconfig() : envconfig(noAdmin)};
        Account const gw("G1");
        auto const usdGw = gw["USD"];
        Account const bob("bob");
        auto const usdBob = bob["USD"];

        env.fund(XRP(10000), gw, bob);
        env.trust(usdGw(1000), bob);

        // this is to provide some USD from gw in the
        // bob account so that it can rightly
        // make offers that give those USDs
        env(pay(gw, bob, usdGw(10)));

        auto const bobSeq = env.seq(bob);
        env(offer(bob, XRP(100), usdBob(1)));
        env(offer(bob, XRP(200), usdGw(2)));
        env(offer(bob, XRP(30), usdGw(6)));

        struct ExpectedOffer
        {
            uint256 key;
            char const* quality;
            AccountID issuer;
            char const* value;
            char const* pays;
        };
        // The returned offers are sorted by index, not by order of insertion
        // or by sequence number: account_offers walks bob's owner directory,
        // which is sorted by key (ApplyView::dirInsert).
        std::vector<ExpectedOffer> offers{
            {
                .key = keylet::offer(bob, SeqProxy::rawSequence(bobSeq)).key,
                .quality = "100000000",
                .issuer = bob,
                .value = "1",
                .pays = "100000000",
            },
            {
                .key = keylet::offer(bob, SeqProxy::rawSequence(bobSeq + 1)).key,
                .quality = "100000000",
                .issuer = gw,
                .value = "2",
                .pays = "200000000",
            },
            {
                .key = keylet::offer(bob, SeqProxy::rawSequence(bobSeq + 2)).key,
                .quality = "5000000",
                .issuer = gw,
                .value = "6",
                .pays = "30000000",
            },
        };
        std::ranges::sort(offers, {}, &ExpectedOffer::key);

        // make the RPC call
        auto const jroOuter = env.rpc("account_offers", bob.human())[jss::result][jss::offers];
        if (BEAST_EXPECT(checkArraySize(jroOuter, 3u)))
        {
            for (unsigned i = 0; i < offers.size(); ++i)
            {
                BEAST_EXPECT(jroOuter[i][jss::quality] == offers[i].quality);
                BEAST_EXPECT(jroOuter[i][jss::taker_gets][jss::currency] == "USD");
                BEAST_EXPECT(
                    jroOuter[i][jss::taker_gets][jss::issuer] == toBase58(offers[i].issuer));
                BEAST_EXPECT(jroOuter[i][jss::taker_gets][jss::value] == offers[i].value);
                BEAST_EXPECT(jroOuter[i][jss::taker_pays] == offers[i].pays);
            }
        }

        // The directory also holds the trust line, which counts toward the
        // limit of a page and gives no offer.
        std::vector<uint256> dir{
            offers[0].key,
            offers[1].key,
            offers[2].key,
            keylet::trustLine(bob, usdGw).key,
        };
        std::ranges::sort(dir);
        auto const lineAt = static_cast<unsigned>(
            std::ranges::find(dir, keylet::trustLine(bob, usdGw).key) - dir.begin());
        // Check that a page of directory items [first, last) returns their offers.
        auto const expectPage = [&](json::Value const& page, unsigned first, unsigned last) {
            std::vector<unsigned> expected;
            for (unsigned i = first; i < last; ++i)
            {
                if (i != lineAt)
                    expected.push_back(i < lineAt ? i : i - 1);
            }
            if (!BEAST_EXPECT(checkArraySize(page, static_cast<unsigned>(expected.size()))))
                return;
            for (unsigned i = 0; i < expected.size(); ++i)
                BEAST_EXPECT(jroOuter[expected[i]] == page[i]);
        };

        {
            // now make a limit (= 1) query for the same data
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::limit] = 1u;
            auto const jrrL1 =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            auto const& jroL1 = jrrL1[jss::offers];
            // there is a difference in the validation of the limit param
            // between admin and non-admin requests. with admin requests, the
            // limit parameter is NOT subject to sane defaults, but with a
            // non-admin there are pre-configured limit ranges applied. That's
            // why we have different BEAST_EXPECT()s here for the two scenarios
            BEAST_EXPECT(checkArraySize(jroL1, asAdmin ? (lineAt == 0 ? 0u : 1u) : 3u));
            BEAST_EXPECT(asAdmin ? checkMarker(jrrL1) : (!jrrL1.isMember(jss::marker)));
            if (asAdmin)
            {
                expectPage(jroL1, 0, 1);

                // second item...with previous marker passed
                jvParams[jss::marker] = jrrL1[jss::marker];
                auto const jrrL2 =
                    env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
                auto const& jroL2 = jrrL2[jss::offers];
                BEAST_EXPECT(checkMarker(jrrL2));
                expectPage(jroL2, 1, 2);

                // last item...with previous marker passed
                jvParams[jss::marker] = jrrL2[jss::marker];
                jvParams[jss::limit] = 10u;
                auto const jrrL3 =
                    env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
                auto const& jroL3 = jrrL3[jss::offers];
                BEAST_EXPECT(!jrrL3.isMember(jss::marker));
                expectPage(jroL3, 2, 4);
            }
            else
            {
                BEAST_EXPECT(jroOuter == jroL1);
            }
        }

        {
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::limit] = 0u;
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'limit'.");
        }
    }

    void
    testBadInput()
    {
        testcase("Bad input");

        using namespace jtx;
        Env env(*this);
        Account const gw("G1");
        auto const usdGw = gw["USD"];
        Account const bob("bob");
        auto const usdBob = bob["USD"];

        env.fund(XRP(10000), gw, bob);
        env.trust(usdGw(1000), bob);

        {
            // no account field
            auto const jrr = env.rpc("account_offers");
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "badSyntax");
            BEAST_EXPECT(jrr[jss::error_code] == RpcBadSyntax);
            BEAST_EXPECT(jrr[jss::error_message] == "Syntax error.");
        }

        {
            // test account non-string
            auto const testInvalidAccountParam = [&](auto const& param) {
                json::Value params;
                params[jss::account] = param;
                auto jrr = env.rpc("json", "account_offers", to_string(params))[jss::result];
                BEAST_EXPECT(jrr[jss::error] == "invalidParams");
                BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'account'.");
            };

            testInvalidAccountParam(1);
            testInvalidAccountParam(1.1);
            testInvalidAccountParam(true);
            testInvalidAccountParam(json::Value(json::ValueType::Null));
            testInvalidAccountParam(json::Value(json::ValueType::Object));
            testInvalidAccountParam(json::Value(json::ValueType::Array));
        }

        {
            // empty string account
            json::Value jvParams;
            jvParams[jss::account] = "";
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "actMalformed");
            BEAST_EXPECT(jrr[jss::error_code] == RpcActMalformed);
            BEAST_EXPECT(jrr[jss::error_message] == "Account malformed.");
            BEAST_EXPECT(jrr.isMember(jss::ledger_current_index));
            BEAST_EXPECT(jrr[jss::validated] == false);
        }

        {
            // bogus account value
            auto const jrr = env.rpc("account_offers", Account("bogus").human())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "actNotFound");
            BEAST_EXPECT(jrr[jss::error_code] == RpcActNotFound);
            BEAST_EXPECT(jrr[jss::error_message] == "Account not found.");
        }

        {
            // bad limit
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::limit] = "0";  // NOT an integer
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'limit', not unsigned integer.");
        }

        {
            // invalid marker
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::marker] = "NOT_A_MARKER";
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECTS(
                jrr[jss::error_message] == "Invalid field 'marker'.", jrr.toStyledString());
        }

        {
            // invalid marker - not a string
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::marker] = 1;
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'marker', not string.");
        }

        {
            // ask for a bad ledger index
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::ledger_index] = 10u;
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "error");
            BEAST_EXPECT(jrr[jss::error] == "lgrNotFound");
            BEAST_EXPECT(jrr[jss::error_code] == RpcLgrNotFound);
            BEAST_EXPECT(jrr[jss::error_message] == "ledgerNotFound");
        }

        {
            // bad limit is reported before a malformed account
            json::Value jvParams;
            jvParams[jss::account] = "";
            jvParams[jss::limit] = "0";
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'limit', not unsigned integer.");
        }

        {
            // bad limit is reported before a nonexistent account
            json::Value jvParams;
            jvParams[jss::account] = Account("bogus").human();
            jvParams[jss::limit] = "0";
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'limit', not unsigned integer.");
        }

        {
            // invalid marker is reported before a missing ledger
            json::Value jvParams;
            jvParams[jss::account] = bob.human();
            jvParams[jss::ledger_index] = 10u;
            jvParams[jss::marker] = "NOT_A_MARKER";
            auto const jrr =
                env.rpc("json", "account_offers", jvParams.toStyledString())[jss::result];
            BEAST_EXPECT(jrr[jss::error] == "invalidParams");
            BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'marker'.");
        }
    }

    void
    run() override
    {
        testSequential(true);
        testSequential(false);
        testBadInput();
        testNonAdminMinLimit();
    }
};

BEAST_DEFINE_TESTSUITE(AccountOffers, rpc, xrpl);

}  // namespace xrpl::test
