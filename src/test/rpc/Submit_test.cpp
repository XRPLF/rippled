#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/jss.h>

#include <memory>
#include <string>
#include <utility>

namespace xrpl::test {

class Submit_test : public beast::unit_test::Suite
{
public:
    void
    testFailHardValidation()
    {
        testcase("fail_hard parameter validation");
        using namespace jtx;
        Env env(*this);
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10000), alice, bob);
        env.close();

        // Lambda to test invalid fail_hard parameter types
        auto const testInvalidFailHard = [&](auto const& param) {
            // Test with tx_blob path
            {
                JTx const jt = env.jt(pay(alice, bob, XRP(1)));
                auto const txBlob = strHex(jt.stx->getSerializer().slice());

                json::Value params;
                params[jss::tx_blob] = txBlob;
                params[jss::fail_hard] = param;
                auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
                BEAST_EXPECT(jrr[jss::error] == "invalidParams");
                BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'fail_hard', not boolean.");
            }

            // Test with tx_json path (deprecated signing)
            {
                json::Value params;
                params[jss::secret] = toBase58(generateSeed("alice"));
                params[jss::tx_json] = pay("alice", "bob", XRP(1));
                params[jss::fail_hard] = param;
                auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
                BEAST_EXPECT(jrr[jss::error] == "invalidParams");
                BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
                BEAST_EXPECT(jrr[jss::error_message] == "Invalid field 'fail_hard', not boolean.");
            }
        };

        // Test all invalid types
        testInvalidFailHard("true");
        testInvalidFailHard("yes");
        testInvalidFailHard(1);
        testInvalidFailHard(0);
        testInvalidFailHard(1.5);
        testInvalidFailHard(json::Value(json::ValueType::Object));
        testInvalidFailHard(json::Value(json::ValueType::Array));

        // Valid boolean values should work (not return invalidParams)
        {
            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            auto const txBlob = strHex(jt.stx->getSerializer().slice());

            json::Value params;
            params[jss::tx_blob] = txBlob;
            params[jss::fail_hard] = true;
            auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
            BEAST_EXPECT(!jrr.isMember(jss::error) || jrr[jss::error] != "invalidParams");
        }
        {
            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            auto const txBlob = strHex(jt.stx->getSerializer().slice());

            json::Value params;
            params[jss::tx_blob] = txBlob;
            params[jss::fail_hard] = false;
            auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
            BEAST_EXPECT(!jrr.isMember(jss::error) || jrr[jss::error] != "invalidParams");
        }
    }

    void
    testSigningNotSupported()
    {
        testcase("Signing not supported");
        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // No close: without an admin port the ledger_accept command that
        // closes a ledger is refused. The open ledger holds the accounts.
        env.fund(XRP(10'000), alice, bob);

        // A caller that is not an admin asks a server that does not sign for
        // others to sign and submit.
        json::Value params;
        params[jss::secret] = toBase58(generateSeed("alice"));
        params[jss::tx_json] = pay(alice, bob, XRP(1));
        auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
        BEAST_EXPECTS(jrr[jss::error] == "notSupported", jrr.toStyledString());
        BEAST_EXPECTS(
            jrr[jss::error_message] == "Signing is not supported by this server.",
            jrr.toStyledString());

        // Nothing was submitted.
        env.require(Balance(bob, XRP(10'000)));
    }

    void
    testSigningSupport()
    {
        testcase("Signing support");
        using namespace jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg = noAdmin(std::move(cfg));
                    cfg->loadFromString("[signing_support]\ntrue");
                    return cfg;
                })};
        Account const alice{"alice"};
        Account const bob{"bob"};
        // No close: without an admin port the ledger_accept command that
        // closes a ledger is refused. The open ledger holds the accounts.
        env.fund(XRP(10'000), alice, bob);

        // A server that signs for others signs and submits for a caller that
        // is not an admin.
        json::Value params;
        params[jss::secret] = toBase58(generateSeed("alice"));
        params[jss::tx_json] = pay(alice, bob, XRP(1));
        auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
        BEAST_EXPECTS(jrr[jss::engine_result] == "tesSUCCESS", jrr.toStyledString());

        env.require(Balance(bob, XRP(10'001)));
    }

    void
    testBadBlob()
    {
        testcase("Bad tx_blob");
        using namespace jtx;
        Env env{*this};

        auto const submitBlob = [&env](std::string const& blob) {
            json::Value params;
            params[jss::tx_blob] = blob;
            return env.rpc("json", "submit", to_string(params))[jss::result];
        };

        {
            // Text that is not hex.
            auto const jrr = submitBlob("zz");
            BEAST_EXPECTS(jrr[jss::error] == "invalidParams", jrr.toStyledString());
        }
        {
            // No bytes.
            auto const jrr = submitBlob("");
            BEAST_EXPECTS(jrr[jss::error] == "invalidParams", jrr.toStyledString());
        }
        {
            // Hex that is not a serialized transaction.
            auto const jrr = submitBlob("00");
            BEAST_EXPECTS(jrr[jss::error] == "invalidTransaction", jrr.toStyledString());
            BEAST_EXPECTS(
                jrr.isMember(jss::error_exception) && !jrr[jss::error_exception].asString().empty(),
                jrr.toStyledString());
        }
    }

    void
    testSubmitResultFields()
    {
        testcase("Submit result fields");
        using namespace jtx;

        {
            // A signed Payment from an account that is not in the ledger.
            // The reference fee is held at 10 drops, so open_ledger_cost
            // below does not depend on UNIT_TEST_REFERENCE_FEE.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->fees.referenceFee = 10;
                        return cfg;
                    })};
            Account const bob{"bob"};
            Account const carol{"carol"};
            env.fund(XRP(10'000), bob);
            env.close();
            env.memoize(carol);

            JTx const jt = env.jt(pay(carol, bob, XRP(1)), Seq(1));
            json::Value params;
            params[jss::tx_blob] = strHex(jt.stx->getSerializer().slice());
            auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
            BEAST_EXPECTS(jrr[jss::engine_result] == "terNO_ACCOUNT", jrr.toStyledString());
            // The reply carries the ledger state, with both
            // sequences 0 for an account that does not exist.
            BEAST_EXPECTS(
                jrr.isMember(jss::account_sequence_next) &&
                    jrr[jss::account_sequence_next].asUInt() == 0,
                jrr.toStyledString());
            BEAST_EXPECTS(
                jrr.isMember(jss::account_sequence_available) &&
                    jrr[jss::account_sequence_available].asUInt() == 0,
                jrr.toStyledString());
            BEAST_EXPECTS(jrr[jss::open_ledger_cost] == "10", jrr.toStyledString());

            env.close();
            env.require(Balance(bob, XRP(10'000)));
        }
        {
            // The same signed Payment, submitted twice before a close.
            Env env{*this};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            json::Value params;
            params[jss::tx_blob] = strHex(jt.stx->getSerializer().slice());
            auto const first = env.rpc("json", "submit", to_string(params))[jss::result];
            BEAST_EXPECTS(first[jss::engine_result] == "tesSUCCESS", first.toStyledString());

            auto const second = env.rpc("json", "submit", to_string(params))[jss::result];
            // The second submission is applied again and gets the
            // result of a used sequence.
            BEAST_EXPECTS(second[jss::engine_result] == "tefPAST_SEQ", second.toStyledString());
            BEAST_EXPECTS(
                second.isMember(jss::applied) && !second[jss::applied].asBool(),
                second.toStyledString());

            // The Payment took effect once.
            env.close();
            env.require(Balance(bob, XRP(10'001)));
        }
        {
            // A signed Payment whose ID the HashRouter holds as bad. The
            // server does not apply it, so the reply carries no ledger state.
            Env env{*this};
            Account const alice{"alice"};
            Account const bob{"bob"};
            env.fund(XRP(10'000), alice, bob);
            env.close();

            JTx const jt = env.jt(pay(alice, bob, XRP(1)));
            env.app().getHashRouter().setFlags(jt.stx->getTransactionID(), HashRouterFlags::BAD);
            json::Value params;
            params[jss::tx_blob] = strHex(jt.stx->getSerializer().slice());
            auto const jrr = env.rpc("json", "submit", to_string(params))[jss::result];
            BEAST_EXPECTS(jrr[jss::engine_result] == "temBAD_SIGNATURE", jrr.toStyledString());
            BEAST_EXPECTS(!jrr.isMember(jss::account_sequence_next), jrr.toStyledString());
            BEAST_EXPECTS(!jrr.isMember(jss::open_ledger_cost), jrr.toStyledString());

            env.close();
            env.require(Balance(bob, XRP(10'000)));
        }
    }

    void
    run() override
    {
        testFailHardValidation();
        testSigningNotSupported();
        testSigningSupport();
        testBadBlob();
        testSubmitResultFields();
    }
};

BEAST_DEFINE_TESTSUITE(Submit, rpc, xrpl);

}  // namespace xrpl::test
