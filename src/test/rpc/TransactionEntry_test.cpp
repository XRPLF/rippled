#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/offer.h>
#include <test/jtx/pay.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/jss.h>

#include <boost/algorithm/string/replace.hpp>

#include <memory>
#include <stdexcept>
#include <string>

namespace xrpl {

class TransactionEntry_test : public beast::unit_test::Suite
{
    void
    testBadInput()
    {
        testcase("Invalid request params");
        using namespace test::jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->fees.referenceFee = 10;
                    return cfg;
                })};

        {
            // no params
            auto const result = env.client().invoke("transaction_entry", {})[jss::result];
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "fieldNotFoundTransaction");
            BEAST_EXPECT(!result.isMember(jss::error_code));
            BEAST_EXPECT(result[jss::error_message].isNull());
        }

        {
            json::Value params{json::ValueType::Object};
            params[jss::ledger] = 20;
            auto const result = env.client().invoke("transaction_entry", params)[jss::result];
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "lgrNotFound");
            BEAST_EXPECT(result[jss::error_code] == RpcLgrNotFound);
            BEAST_EXPECT(result[jss::error_message] == "ledgerNotFound");
        }

        {
            json::Value params{json::ValueType::Object};
            params[jss::ledger] = "current";
            params[jss::tx_hash] = "DEADBEEF";
            auto const result = env.client().invoke("transaction_entry", params)[jss::result];
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "notYetImplemented");
            BEAST_EXPECT(!result.isMember(jss::error_code));
            BEAST_EXPECT(result[jss::error_message].isNull());
        }

        {
            // No ledger selects the current one, not any ledger.
            json::Value params{json::ValueType::Object};
            params[jss::tx_hash] =
                "E2FE8D4AF3FCC3944DDF6CD8CDDC5E3F0AD50863EF8919AFEF10CB6408CD4D05";
            auto const result = env.client().invoke("transaction_entry", params)[jss::result];
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "notYetImplemented");
            BEAST_EXPECT(!result.isMember(jss::error_code));
            BEAST_EXPECT(result[jss::error_message].isNull());
            BEAST_EXPECT(result.isMember(jss::ledger_current_index));
            BEAST_EXPECT(!result.isMember(jss::ledger_hash));
            BEAST_EXPECT(result[jss::validated] == false);
        }

        {
            json::Value params{json::ValueType::Object};
            params[jss::ledger] = "closed";
            params[jss::tx_hash] = "DEADBEEF";
            auto const result = env.client().invoke("transaction_entry", params)[jss::result];
            BEAST_EXPECT(!result[jss::ledger_hash].asString().empty());
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "malformedRequest");
            BEAST_EXPECT(!result.isMember(jss::error_code));
            BEAST_EXPECT(result[jss::error_message].isNull());
        }

        for (auto const type : {json::ValueType::Object, json::ValueType::Array})
        {
            json::Value params{json::ValueType::Object};
            params[jss::ledger] = "closed";
            params[jss::tx_hash] = json::Value{type};
            auto const result = env.client().invoke("transaction_entry", params)[jss::result];
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "malformedRequest");
            BEAST_EXPECT(!result.isMember(jss::error_code));
            BEAST_EXPECT(result[jss::error_message].isNull());
        }

        std::string const txHash{
            "E2FE8D4AF3FCC3944DDF6CD8CDDC5E3F0AD50863EF8919AFEF10CB6408CD4D05"};

        // Command line format
        {
            // No arguments
            json::Value const result{env.rpc("transaction_entry")};
            BEAST_EXPECT(result[jss::ledger_hash].asString().empty());
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "badSyntax");
            BEAST_EXPECT(result[jss::error_code] == RpcBadSyntax);
            BEAST_EXPECT(result[jss::error_message] == "Syntax error.");
        }

        {
            // One argument
            json::Value const result{env.rpc("transaction_entry", txHash)};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "badSyntax");
            BEAST_EXPECT(result[jss::error_code] == RpcBadSyntax);
            BEAST_EXPECT(result[jss::error_message] == "Syntax error.");
        }

        {
            // First argument with too few characters
            json::Value const result{env.rpc("transaction_entry", txHash.substr(1), "closed")};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid parameters.");
        }

        {
            // First argument with too many characters
            json::Value const result{env.rpc("transaction_entry", txHash + "A", "closed")};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid parameters.");
        }

        {
            // Second argument not valid
            json::Value const result{env.rpc("transaction_entry", txHash, "closer")};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid parameters.");
        }

        {
            // Ledger index of 0 is not valid
            json::Value const result{env.rpc("transaction_entry", txHash, "0")};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "invalidParams");
            BEAST_EXPECT(result[jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(result[jss::error_message] == "Invalid parameters.");
        }

        {
            // Three arguments
            json::Value const result{env.rpc("transaction_entry", txHash, "closed", "extra")};
            BEAST_EXPECT(result[jss::status] == "error");
            BEAST_EXPECT(result[jss::error] == "badSyntax");
            BEAST_EXPECT(result[jss::error_code] == RpcBadSyntax);
            BEAST_EXPECT(result[jss::error_message] == "Syntax error.");
        }

        {
            // Valid structure, but transaction not found.
            json::Value const result{env.rpc("transaction_entry", txHash, "closed")};
            BEAST_EXPECT(!result[jss::result][jss::ledger_hash].asString().empty());
            BEAST_EXPECT(result[jss::result][jss::status] == "error");
            BEAST_EXPECT(result[jss::result][jss::error] == "transactionNotFound");
            BEAST_EXPECT(!result[jss::result].isMember(jss::error_code));
            BEAST_EXPECT(result[jss::result][jss::error_message].isNull());
        }
    }

    void
    testRequest(unsigned apiVersion)
    {
        testcase("Basic request API version " + std::to_string(apiVersion));
        using namespace test::jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->fees.referenceFee = 10;
                    return cfg;
                })};

        Account const a1{"A1"};
        Account const a2{"A2"};

        auto const checkTx = [this, &env, &a1, &a2, apiVersion](
                                 int index,
                                 std::string const txhash,
                                 std::string const expectedJson = "",
                                 std::string const expectedLedgerHash = "",
                                 std::string const closeTimeIso = "") {
            // first request using ledger_index to lookup
            json::Value const resIndex{
                [&env, index, &txhash, apiVersion] {
                    json::Value params{json::ValueType::Object};
                    params[jss::ledger_index] = index;
                    params[jss::tx_hash] = txhash;
                    params[jss::api_version] = apiVersion;
                    return env.client().invoke("transaction_entry", params)[jss::result];
                }(),
            };

            if (!BEAST_EXPECT(resIndex.isMember(jss::tx_json)))
                return;

            BEAST_EXPECT(resIndex[jss::validated] == true);
            BEAST_EXPECT(resIndex[jss::ledger_index] == index);
            BEAST_EXPECT(resIndex[jss::ledger_hash] == expectedLedgerHash);
            if (apiVersion > 1)
            {
                BEAST_EXPECT(resIndex[jss::hash] == txhash);
                BEAST_EXPECT(!resIndex[jss::tx_json].isMember(jss::hash));
                BEAST_EXPECT(!resIndex[jss::tx_json].isMember(jss::Amount));

                if (BEAST_EXPECT(!closeTimeIso.empty()))
                    BEAST_EXPECT(resIndex[jss::close_time_iso] == closeTimeIso);
            }
            else
            {
                BEAST_EXPECT(resIndex[jss::tx_json][jss::hash] == txhash);
                BEAST_EXPECT(!resIndex.isMember(jss::hash));
                BEAST_EXPECT(!resIndex.isMember(jss::close_time_iso));
            }

            if (!expectedJson.empty())
            {
                // The expected JSON names the accounts, their public keys and
                // the signature of the transaction in the ledger, which all
                // come from the account keys.
                std::string text{expectedJson};
                boost::algorithm::replace_all(text, "{A1}", a1.human());
                boost::algorithm::replace_all(text, "{A2}", a2.human());
                boost::algorithm::replace_all(text, "{A1 key}", strHex(a1.pk()));
                boost::algorithm::replace_all(text, "{A2 key}", strHex(a2.pk()));
                uint256 id;
                if (auto const tx = id.parseHex(txhash) ? env.closed()->txRead(id).first : nullptr)
                {
                    boost::algorithm::replace_all(
                        text, "{signature}", strHex(tx->getFieldVL(sfTxnSignature)));
                }
                json::Value expected;
                json::Reader().parse(text, expected);
                if (rpc::containsError(expected))
                    Throw<std::runtime_error>("Internal JSONRPC_test error.  Bad test JSON.");

                for (auto memberIt = expected.begin(); memberIt != expected.end(); memberIt++)
                {
                    auto const name = memberIt.memberName();
                    if (BEAST_EXPECT(resIndex[jss::tx_json].isMember(name)))
                    {
                        auto const received = resIndex[jss::tx_json][name];
                        BEAST_EXPECTS(
                            received == *memberIt,
                            txhash + " contains \n\"" + name + "\": "  //
                                + to_string(received)                  //
                                + " but expected "                     //
                                + to_string(expected));
                    }
                }
            }

            // second request using ledger_hash to lookup and verify
            // both responses match
            {
                json::Value params{json::ValueType::Object};
                params[jss::ledger_hash] = resIndex[jss::ledger_hash];
                params[jss::tx_hash] = txhash;
                params[jss::api_version] = apiVersion;
                json::Value const resHash =
                    env.client().invoke("transaction_entry", params)[jss::result];
                BEAST_EXPECT(resHash == resIndex);
            }

            // Use the command line form with the index.
            json::Value const clIndex{
                env.rpc(apiVersion, "transaction_entry", txhash, std::to_string(index)),
            };
            BEAST_EXPECT(clIndex["result"] == resIndex);

            // Use the command line form with the ledger_hash.
            json::Value const clHash{
                env.rpc(
                    apiVersion, "transaction_entry", txhash, resIndex[jss::ledger_hash].asString()),
            };
            BEAST_EXPECT(clHash["result"] == resIndex);
        };

        env.fund(XRP(10000), a1);
        auto const fund1Tx = to_string(env.tx()->getTransactionID());

        env.fund(XRP(10000), a2);
        auto const fund2Tx = to_string(env.tx()->getTransactionID());

        env.close();

        // these are actually AccountSet txs because fund does two txs and
        // env.tx only reports the last one
        checkTx(
            env.closed()->seq(),
            fund1Tx,
            R"({
            "Account" : "{A1}",
            "Fee" : "10",
            "Sequence" : 3,
            "SetFlag" : 8,
            "SigningPubKey" : "{A1 key}",
            "TransactionType" : "AccountSet",
            "TxnSignature" : "{signature}",
})",
            to_string(env.closed()->header().hash),
            "2000-01-01T00:00:10Z");
        checkTx(
            env.closed()->seq(),
            fund2Tx,
            R"({
            "Account" : "{A2}",
            "Fee" : "10",
            "Sequence" : 3,
            "SetFlag" : 8,
            "SigningPubKey" : "{A2 key}",
            "TransactionType" : "AccountSet",
            "TxnSignature" : "{signature}",
})",
            to_string(env.closed()->header().hash),
            "2000-01-01T00:00:10Z");

        env.trust(a2["USD"](1000), a1);
        // the trust tx is actually a payment since the trust method
        // refunds fees with a payment after TrustSet..so just ignore the type
        // in the check below
        auto const trustTx = to_string(env.tx()->getTransactionID());

        env(pay(a2, a1, a2["USD"](5)));
        auto const payTx = to_string(env.tx()->getTransactionID());
        env.close();

        checkTx(
            env.closed()->seq(),
            trustTx,
            R"({
            "Account" : "rHb9CJAWyB4rj91VRWn96DkukG4bwdtyTh",
            "DeliverMax" : "10",
            "Destination" : "{A1}",
            "Fee" : "10",
            "Flags" : 2147483648,
            "Sequence" : 3,
            "SigningPubKey" : "0330E7FC9D56BB25D6893BA3F317AE5BCF33B3291BD63DB32654A313222F7FD020",
            "TransactionType" : "Payment",
            "TxnSignature" : "{signature}",
})",
            to_string(env.closed()->header().hash),
            "2000-01-01T00:00:20Z");

        checkTx(
            env.closed()->seq(),
            payTx,
            R"({
            "Account" : "{A2}",
            "DeliverMax" :
            {
                "currency" : "USD",
                "issuer" : "{A2}",
                "value" : "5"
            },
            "Destination" : "{A1}",
            "Fee" : "10",
            "Flags" : 2147483648,
            "Sequence" : 4,
            "SigningPubKey" : "{A2 key}",
            "TransactionType" : "Payment",
            "TxnSignature" : "{signature}",
})",
            to_string(env.closed()->header().hash),
            "2000-01-01T00:00:20Z");

        env(offer(a2, XRP(100), a2["USD"](1)));
        auto const offerTx = to_string(env.tx()->getTransactionID());

        env.close();
        checkTx(
            env.closed()->seq(),
            offerTx,
            R"({
            "Account" : "{A2}",
            "Fee" : "10",
            "Sequence" : 5,
            "SigningPubKey" : "{A2 key}",
            "TakerGets" :
            {
                "currency" : "USD",
                "issuer" : "{A2}",
                "value" : "1"
            },
            "TakerPays" : "100000000",
            "TransactionType" : "OfferCreate",
            "TxnSignature" : "{signature}",
})",
            to_string(env.closed()->header().hash),
            "2000-01-01T00:00:30Z");
    }

public:
    void
    run() override
    {
        testBadInput();
        forAllApiVersions([this](unsigned apiVersion) { testRequest(apiVersion); });
    }
};

BEAST_DEFINE_TESTSUITE(TransactionEntry, rpc, xrpl);

}  // namespace xrpl
