#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/amount.h>
#include <test/jtx/mpt.h>
#include <test/jtx/pay.h>

#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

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
    testBuildPathInvalidAsset()
    {
        testcase("build_path with invalid asset");
        using namespace jtx;

        Account const alice{"alice"};
        Account const carol{"carol"};
        Account const gw{"gw"};

        auto const makeParams = [&](json::Value const& txJson) {
            json::Value params;
            params[jss::secret] = toBase58(generateSeed("alice"));
            params[jss::tx_json] = txJson;
            params[jss::build_path] = true;
            return params;
        };

        auto const iou = [](std::string const& currency, std::string const& issuer) {
            json::Value amount;
            amount[jss::currency] = currency;
            amount[jss::issuer] = issuer;
            amount[jss::value] = "1";
            return amount;
        };

        auto const mpt = [](MPTID const& id) {
            return STAmount{id, 1}.getJson(JsonOptions::Values::None);
        };

        auto const payment = [&](Account const& dst,
                                 json::Value const& amount,
                                 std::optional<json::Value> const& sendMax = std::nullopt) {
            auto txJson = pay(alice, dst, XRP(1));
            txJson[jss::Amount] = amount;
            if (sendMax)
                txJson[jss::SendMax] = *sendMax;
            return txJson;
        };

        // Lambda to verify that a tx is rejected with zero issuer in Amount or SendMax.
        auto const expectInvalid =
            [&](Env& env, json::Value const& txJson, std::string const& field) {
                auto const params = makeParams(txJson);
                for (auto const* method : {"sign", "submit"})
                {
                    auto const jrr = env.rpc("json", method, to_string(params))[jss::result];
                    BEAST_EXPECT(jrr[jss::error] == "invalidParams");
                    BEAST_EXPECT(jrr[jss::error_code] == RpcInvalidParams);
                    BEAST_EXPECT(jrr[jss::error_message] == rpc::invalidFieldMessage(field));
                }
            };

        // Lambda to verify that a transaction is accepted with valid assets in Amount and SendMax
        auto const expectAccepted = [&](Env& env, json::Value const& txJson) {
            auto const jrr = env.rpc("json", "sign", to_string(makeParams(txJson)))[jss::result];
            BEAST_EXPECT(jrr[jss::status] == "success");
        };

        auto const usd = iou("USD", gw.human());

        // Test zero issuer MPT in Amount or SendMax with build_path enabled.
        {
            Env env{*this, testableAmendments()};
            env.fund(XRP(10000), alice, carol, gw);
            env.close();

            for (auto const& badID : {
                     MPTID{0},
                     makeMptID(1, xrpAccount()),
                     makeMptID(std::numeric_limits<std::uint32_t>::max(), xrpAccount()),
                 })
            {
                expectInvalid(env, payment(carol, mpt(badID)), "tx_json.Amount");
                expectInvalid(env, payment(carol, usd, mpt(badID)), "tx_json.SendMax");
                expectInvalid(env, payment(carol, mpt(badID), mpt(badID)), "tx_json.Amount");
            }
        }

        // Test zero issuer IOU in Amount or SendMax with build_path enabled.
        {
            Env env{*this, testableAmendments()};
            env.fund(XRP(10000), alice, carol, gw);
            env.close();

            auto const zeroHex = std::string(40, '0');

            for (auto const& badIOU : {
                     iou("USD", toBase58(xrpAccount())),
                     iou("USD", zeroHex),
                     iou("0158415500000000C1F76FF6ECB0BAC600000000", toBase58(xrpAccount())),
                     iou(zeroHex, gw.human()),
                     iou(strHex(badCurrency()), gw.human()),
                 })
            {
                expectInvalid(env, payment(carol, badIOU), "tx_json.Amount");
                expectInvalid(env, payment(carol, usd, badIOU), "tx_json.SendMax");
                expectInvalid(env, payment(carol, badIOU, badIOU), "tx_json.Amount");
            }
        }

        // Valid assets can pass.
        {
            Env env{*this, testableAmendments()};
            env.fund(XRP(10000), alice, carol, gw);
            env.close();

            MPTTester const gwMPT(
                {.env = env, .issuer = gw, .holders = {alice, carol}, .pay = 100});

            auto const xrp = XRP(1).value().getJson(JsonOptions::Values::None);
            auto const validMPT = mpt(gwMPT.issuanceID());

            expectAccepted(env, payment(carol, usd));
            expectAccepted(env, payment(carol, validMPT));
            expectAccepted(env, payment(carol, usd, validMPT));
            // XRP's issuer is the zero account, it is valid.
            expectAccepted(env, payment(carol, xrp, usd));
            expectAccepted(env, payment(carol, usd, xrp));
            expectAccepted(env, payment(carol, xrp, validMPT));
        }
    }

    void
    run() override
    {
        testFailHardValidation();
        testBuildPathInvalidAsset();
    }
};

BEAST_DEFINE_TESTSUITE(Submit, rpc, xrpl);

}  // namespace xrpl::test
