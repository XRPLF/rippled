#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/ThrowingLogs.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/pay.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/jss.h>

#include <format>
#include <memory>
#include <string>
#include <string_view>

namespace xrpl::test {

class ErrorReplies_test : public beast::unit_test::Suite
{
    void
    testTheReplyStatusOfTheRipplerpc3Envelope()
    {
        testcase(
            "The ripplerpc 3.0 envelope answers 200 for four codes and the table status for each "
            "other code");

        using namespace jtx;
        Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg->loadFromString(std::format("[{}]\ntrue", Sections::kSigningSupport));
                    return cfg;
                })};

        Account const alice{"alice"};
        // Never funded, so the ledger holds no entry for it.
        Account const absent{"absent"};
        env.fund(XRP(10000), alice);
        env.close();

        // Accepted by the signing checks, so the request reaches the two conditions below.
        // `sign_for` does not fill in the fee or the sequence, so the test names both.
        auto const accountSet = [&env, &alice] {
            json::Value tx;
            tx[jss::Account] = alice.human();
            tx[jss::TransactionType] = jss::AccountSet;
            tx[jss::SigningPubKey] = "";
            tx[jss::Fee] = (8 * env.current()->fees().base).jsonClipped();
            tx[jss::Sequence] = env.seq(alice);
            return tx;
        };

        auto const account = [](std::string_view ident) {
            json::Value params(json::ValueType::Object);
            params[jss::account] = std::string{ident};
            return params;
        };

        auto const secret = toBase58(generateSeed("alice"));

        // `sign` single-signs, so a transaction already carrying `Signers` is multisigned.
        json::Value multisigned(json::ValueType::Object);
        multisigned[jss::secret] = secret;
        multisigned[jss::tx_json] = accountSet();
        multisigned[jss::tx_json][jss::Signers] = json::ValueType::Array;

        // `sign_for` multisigns, so a transaction already carrying `TxnSignature` is
        // single-signed.
        json::Value singleSigned(json::ValueType::Object);
        singleSigned[jss::account] = alice.human();
        singleSigned[jss::secret] = secret;
        singleSigned[jss::tx_json] = accountSet();
        singleSigned[jss::tx_json][jss::TxnSignature] = "DEADBEEF";

        // A fee limit of zero is below each fee, so `sign` reports `highFee`.
        json::Value highFee(json::ValueType::Object);
        highFee[jss::secret] = secret;
        highFee[jss::fee_mult_max] = 0;
        highFee[jss::tx_json] = pay(alice, env.master, XRP(1));

        // The status of the reply is a literal, so that a wrong envelope fails. The error table
        // names another status for each of the first four codes.
        struct Case
        {
            std::string_view method;
            json::Value params;
            ErrorCodeI code;
            unsigned replyStatus = 200;
        };

        for (auto const& [method, params, code, replyStatus] : {
                 Case{
                     .method = "account_info",
                     .params = account("bogus"),
                     .code = RpcActMalformed,
                 },
                 Case{
                     .method = "account_info",
                     .params = account(absent.human()),
                     .code = RpcActNotFound,
                 },
                 Case{
                     .method = "sign",
                     .params = multisigned,
                     .code = RpcAlreadyMultisig,
                 },
                 Case{
                     .method = "sign_for",
                     .params = singleSigned,
                     .code = RpcAlreadySingleSig,
                 },
                 Case{
                     .method = "account_info",
                     .params = json::Value(json::ValueType::Object),
                     .code = RpcInvalidParams,
                     .replyStatus = 400,
                 },
                 Case{
                     .method = "no_such_method",
                     .params = json::Value(json::ValueType::Object),
                     .code = RpcUnknownCommand,
                     .replyStatus = 405,
                 },
                 Case{
                     .method = "sign",
                     .params = highFee,
                     .code = RpcHighFee,
                     .replyStatus = 402,
                 },
             })
        {
            auto const label = std::string{rpc::getErrorInfo(code).token.cStr()};

            auto const reply = postAtRippleRpc(env, method, rpc::kRippleRpcVersion3, params);
            BEAST_EXPECTS(static_cast<unsigned>(reply.status) == replyStatus, label);
            auto const& error = errorObject(reply.json);
            BEAST_EXPECTS(error[jss::error] == label, label);
            BEAST_EXPECTS(error[jss::error_code] == code, label);
        }
    }

    void
    testAnInternalErrorAnswers500()
    {
        testcase("An internal error answers 500 in the ripplerpc 3.0 envelope");

        using namespace jtx;

        // The sink throws at the first trace question after the `doRpcCommand:` line.
        Mutex<ThrowingSinkState> state;
        Env env{
            *this,
            envconfig(),
            std::make_unique<ThrowingLogs>(state, "Server", "doRpcCommand:"),
            beast::Severity::Trace};

        auto const reply = postAtRippleRpc(env, "ping", rpc::kRippleRpcVersion3);
        BEAST_EXPECTS(static_cast<unsigned>(reply.status) == 500, reply.body);
        BEAST_EXPECTS(errorObject(reply.json)[jss::error_code] == RpcInternal, reply.body);
    }

    void
    testHandlerErrorsBelowApiVersion3()
    {
        testcase("A handler error is its token alone at API versions 1 and 2");

        using namespace jtx;
        Env env{*this};

        // One request is sufficient for the envelopes. `TransactionEntry_test` has each token.
        static constexpr std::string_view kToken = "transactionNotFound";
        json::Value params(json::ValueType::Object);
        params[jss::ledger_index] = "closed";
        params[jss::tx_hash] = "E2FE8D4AF3FCC3944DDF6CD8CDDC5E3F0AD50863EF8919AFEF10CB6408CD4D05";

        for (auto const apiVersion : {1u, 2u})
        {
            auto const label = std::format("{} at version {}", kToken, apiVersion);
            params[jss::api_version] = apiVersion;

            // The 2.0 and the 3.0 envelope answer 200, because the error has no code. The `code`
            // and the `message` of the envelope are null.
            for (auto const ripplerpc : {rpc::kRippleRpcVersion2, rpc::kRippleRpcVersion3})
            {
                auto const reply = postAtRippleRpc(env, "transaction_entry", ripplerpc, params);
                BEAST_EXPECTS(reply.status == kOk, label);
                auto const& error = errorObject(reply.json);
                BEAST_EXPECTS(error[jss::error] == std::string{kToken}, label);
                BEAST_EXPECTS(error[jss::error_code].isNull(), label);
                BEAST_EXPECTS(error[jss::code].isNull(), label);
                BEAST_EXPECTS(error[jss::message].isNull(), label);
                BEAST_EXPECTS(error[jss::status] == jss::error, label);
                BEAST_EXPECTS(!error.isMember(jss::error_message), label);
                BEAST_EXPECTS(!error.isMember(jss::request), label);
            }

            // The 1.0 envelope reports the token and the request, with no code and no message.
            {
                auto const reply =
                    postAtRippleRpc(env, "transaction_entry", rpc::kRippleRpcVersion1, params);
                BEAST_EXPECTS(reply.status == kOk, label);
                auto const& result = memberOf(reply.json, jss::result);
                BEAST_EXPECTS(result[jss::error] == std::string{kToken}, label);
                BEAST_EXPECTS(!result.isMember(jss::error_code), label);
                BEAST_EXPECTS(!result.isMember(jss::error_message), label);
                BEAST_EXPECTS(result.isMember(jss::request), label);
            }
        }
    }

    void
    testInvalidTransactionReportsItsDetail()
    {
        testcase("An invalid transaction reports its detail");

        using namespace jtx;
        Env env{*this};

        // `submit` reports a blob that is not a transaction. `simulate` reports a `tx_json` from
        // which no transaction can be built, here for a field that `AccountSet` does not allow.
        json::Value blob(json::ValueType::Object);
        blob[jss::tx_blob] = "DEADBEEF";

        json::Value disallowedField(json::ValueType::Object);
        disallowedField[jss::tx_json][jss::TransactionType] = "AccountSet";
        disallowedField[jss::tx_json][jss::Account] = env.master.human();
        disallowedField[jss::tx_json][jss::Destination] = env.master.human();

        struct Case
        {
            std::string_view method;
            json::Value params;
        };
        for (auto const& [method, params] : {
                 Case{.method = "submit", .params = blob},
                 Case{.method = "simulate", .params = disallowedField},
             })
        {
            for (auto const apiVersion : {1u, 2u})
            {
                auto versioned = params;
                versioned[jss::api_version] = apiVersion;
                for (auto const ripplerpc : {rpc::kRippleRpcVersion3, rpc::kRippleRpcVersion2})
                {
                    auto const label = std::format(
                        "{} with ripplerpc {} at version {}", method, ripplerpc, apiVersion);
                    auto const reply = postAtRippleRpc(env, method, ripplerpc, versioned);
                    // The error has no code, so each envelope answers 200.
                    BEAST_EXPECTS(reply.status == kOk, label);
                    auto const& error = errorObject(reply.json);
                    BEAST_EXPECTS(error[jss::error] == "invalidTransaction", label);
                    BEAST_EXPECTS(error[jss::error_code].isNull(), label);
                    BEAST_EXPECTS(error[jss::code].isNull(), label);
                    BEAST_EXPECTS(error[jss::message].isNull(), label);
                    BEAST_EXPECTS(
                        error[jss::error_exception].isString() &&
                            !error[jss::error_exception].asString().empty(),
                        label);
                }
            }
        }
    }

    void
    testAnErrorWithNoMessageAtTheDebugLogLevel()
    {
        testcase("An error with no message has no error_message member at the debug log level");

        using namespace jtx;

        // `transaction_entry` reports `notYetImplemented` for the open ledger, with no message.
        json::Value params(json::ValueType::Object);
        params[jss::ledger] = "current";
        params[jss::tx_hash] = "E2FE8D4AF3FCC3944DDF6CD8CDDC5E3F0AD50863EF8919AFEF10CB6408CD4D05";

        std::string logs;
        {
            Env env = capturingEnv(*this, logs, beast::Severity::Debug);

            // An empty value stands for a request with no `ripplerpc`.
            for (std::string_view const ripplerpc : {"", "1.0", "2.0", "3.0"})
            {
                auto const label = std::format("ripplerpc '{}'", ripplerpc);
                auto const reply = ripplerpc.empty()
                    ? post(env, makeRequest("transaction_entry", params))
                    : postAtRippleRpc(env, "transaction_entry", std::string{ripplerpc}, params);
                auto const& error = reply.json.isMember(jss::result)
                    ? memberOf(reply.json, jss::result)
                    : errorObject(reply.json);
                BEAST_EXPECTS(error[jss::error] == "notYetImplemented", label);
                BEAST_EXPECTS(!error.isMember(jss::error_message), label);
            }
        }
        // The server wrote the debug line of each error.
        BEAST_EXPECT(logs.contains("rpcError: "));
    }

public:
    void
    run() override
    {
        testTheReplyStatusOfTheRipplerpc3Envelope();
        testAnInternalErrorAnswers500();
        testHandlerErrorsBelowApiVersion3();
        testInvalidTransactionReportsItsDetail();
        testAnErrorWithNoMessageAtTheDebugLogLevel();
    }
};

BEAST_DEFINE_TESTSUITE(ErrorReplies, rpc, xrpl);

}  // namespace xrpl::test
