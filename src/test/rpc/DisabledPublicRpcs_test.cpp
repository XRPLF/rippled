#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>
#include <xrpld/rpc/ServerHandler.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/jss.h>

#include <exception>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

namespace xrpl::test {

class DisabledPublicRpcs_test : public beast::unit_test::Suite
{
    static std::unique_ptr<Config>
    disablePing(std::unique_ptr<Config> cfg)
    {
        cfg->loadFromString(std::string("[") + Sections::kDisabledPublicRpcs + "]\nping");
        return cfg;
    }

    void
    testDispatch()
    {
        testcase("Dispatch");

        using namespace jtx;

        {
            // Non-admin: the listed method is rejected, others still run.
            Env env(*this, envconfig([](std::unique_ptr<Config> cfg) {
                return noAdmin(disablePing(std::move(cfg)));
            }));

            BEAST_EXPECT(env.rpc("ping")[jss::result][jss::error] == "notSupported");
            BEAST_EXPECT(env.rpc("server_info")[jss::result][jss::status] == "success");
        }

        {
            // Admin: the listed method still runs.
            Env env(*this, envconfig(disablePing));

            BEAST_EXPECT(env.rpc("ping")[jss::result][jss::status] == "success");
        }
    }

    void
    testStartupCheck()
    {
        testcase("Startup check");

        // The log output if the check throws, or nullopt if it passes.
        auto const check = [](std::string const& methods) -> std::optional<std::string> {
            Config c;
            c.loadFromString(std::string("[") + Sections::kDisabledPublicRpcs + "]\n" + methods);
            std::ostringstream log;
            try
            {
                checkDisabledPublicRpcs(c, log);
            }
            catch (std::exception const&)
            {
                return log.str();
            }
            return std::nullopt;
        };

        BEAST_EXPECT(check("ping\nsimulate\n") == std::nullopt);
        BEAST_EXPECT(
            check("no_such_method\nping\nunknown_method\n") ==
            "Unknown methods in [disabled_public_rpcs]: 'no_such_method', 'unknown_method'");
    }

public:
    void
    run() override
    {
        testDispatch();
        testStartupCheck();
    }
};

BEAST_DEFINE_TESTSUITE(DisabledPublicRpcs, rpc, xrpl);

}  // namespace xrpl::test
