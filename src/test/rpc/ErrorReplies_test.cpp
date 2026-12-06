#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/ThrowingLogs.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>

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

public:
    void
    run() override
    {
        testTheReplyStatusOfTheRipplerpc3Envelope();
        testAnInternalErrorAnswers500();
    }
};

BEAST_DEFINE_TESTSUITE(ErrorReplies, rpc, xrpl);

}  // namespace xrpl::test
