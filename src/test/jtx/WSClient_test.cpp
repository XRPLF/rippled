#include <test/jtx/Env.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/amount.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/jss.h>

#include <chrono>
#include <string>

namespace xrpl::test {

class WSClient_test : public beast::unit_test::Suite
{
public:
    void
    testSmoke()
    {
        testcase("smoke");
        using namespace jtx;
        Env env(*this);
        auto wsc = makeWSClient(env.app().config());
        {
            json::Value jv;
            jv["streams"] = json::ValueType::Array;
            jv["streams"].append("ledger");
        }
        env.fund(XRP(10000), "alice");
        env.close();
        auto const jv = wsc->getMsg(std::chrono::seconds(1));
        pass();
    }

    void
    testGracefulDisconnect()
    {
        testcase("graceful disconnect");
        using namespace jtx;
        using namespace std::chrono;

        Env env(*this);
        auto wsc = makeWSClient(env.app().config());

        // Put real traffic on the connection before closing it.
        json::Value stream;
        stream["streams"] = json::ValueType::Array;
        stream["streams"].append("ledger");
        auto const sub = wsc->invoke("subscribe", stream);
        BEAST_EXPECT(sub.isMember("result") || sub.isMember("status"));

        // disconnect() performs a graceful WebSocket closing handshake and
        // blocks until the server acknowledges. On loopback that completes in
        // well under its internal 1s timeout; only a broken async_close/ack
        // coordination would fall through to the force-close path at ~1s. A
        // generous bound keeps this from flaking under load while still
        // catching that regression.
        auto const start = steady_clock::now();
        wsc->disconnect();
        auto const elapsed = duration_cast<milliseconds>(steady_clock::now() - start);
        BEAST_EXPECT(elapsed < milliseconds{750});

        // disconnect() must be idempotent: a second call (and the subsequent
        // destructor) must not hang, double-close, or crash.
        wsc->disconnect();
        pass();
    }

    void
    testInvokeReadsBothEnvelopes()
    {
        testcase("invoke gives a reply of each API version the legacy shape");

        using namespace jtx;
        Env env(*this);

        json::Value params(json::ValueType::Object);
        params[jss::account] = "rNotAnAccountAtAll";

        for (auto const apiVersion : {1u, 3u})
        {
            auto wsc = makeWSClient(env.app().config(), false, 2, {}, apiVersion);
            auto const reply = wsc->invoke("account_info", params);
            auto const label = std::to_string(apiVersion);

            // The error is under `result`, and the token is at the top level too.
            auto const& result = memberOf(reply, jss::result);
            BEAST_EXPECTS(memberOf(result, jss::error) == "actMalformed", label);
            BEAST_EXPECTS(memberOf(result, jss::status) == jss::error, label);
            BEAST_EXPECTS(memberOf(reply, jss::error) == "actMalformed", label);
            BEAST_EXPECTS(memberOf(result, jss::error_message) == "Account malformed.", label);

            // A success keeps the `id` at the top level.
            auto const ok = wsc->invoke("server_info", json::Value(json::ValueType::Object));
            BEAST_EXPECTS(!memberOf(ok, jss::id).isNull(), label);
            BEAST_EXPECTS(memberOf(memberOf(ok, jss::result), jss::status) == jss::success, label);
        }
    }

    void
    run() override
    {
        testSmoke();
        testGracefulDisconnect();
        testInvokeReadsBothEnvelopes();
    }
};

BEAST_DEFINE_TESTSUITE(WSClient, jtx, xrpl);

}  // namespace xrpl::test
