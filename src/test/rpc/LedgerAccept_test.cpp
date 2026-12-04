#include <test/jtx/Env.h>
#include <test/jtx/HandlerContext.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/handlers/Handlers.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/jss.h>

namespace xrpl::test {

class LedgerAccept_test : public beast::unit_test::Suite
{
    void
    testNeedsAStandAloneServer()
    {
        testcase("ledger_accept needs a stand-alone server");

        using namespace jtx;

        TempDir const databases;
        Env env{*this, networkedWithNoPeers(envconfig(), databases)};
        if (!BEAST_EXPECT(!env.app().config().standalone()))
            return;

        // `ledger_accept` needs a current ledger, which a server without peers does not have, so
        // a request stops before the handler. The handler is called directly.
        HandlerContext call{env, Role::ADMIN, env.app().getOPs(), env.journal};
        auto const closedBefore = env.closed()->header().seq;
        for (auto const apiVersion : {1u, 2u, 3u})
        {
            call.context.apiVersion = apiVersion;
            auto const result = doLedgerAccept(call.context);
            BEAST_EXPECTS(result[jss::error] == "notStandAlone", to_string(result));
            if (apiVersion < 3u)
            {
                // The reply has the token only.
                BEAST_EXPECTS(result.size() == 1, to_string(result));
            }
            else
            {
                BEAST_EXPECTS(result[jss::error_code] == RpcNotStandAlone, to_string(result));
                BEAST_EXPECTS(
                    result[jss::error_message] == "Server is not running stand-alone.",
                    to_string(result));
            }
            // The server closed no ledger.
            BEAST_EXPECTS(!result.isMember(jss::ledger_current_index), to_string(result));
            BEAST_EXPECT(env.closed()->header().seq == closedBefore);
        }
    }

public:
    void
    run() override
    {
        testNeedsAStandAloneServer();
    }
};

BEAST_DEFINE_TESTSUITE(LedgerAccept, rpc, xrpl);

}  // namespace xrpl::test
