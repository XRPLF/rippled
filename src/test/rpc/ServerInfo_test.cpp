
#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/TrustedPublisherServer.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/noop.h>
#include <test/jtx/ter.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/app/main/BasicApp.h>
#include <xrpld/app/misc/ValidatorSite.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/chrono.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/NetworkOPs.h>

#include <chrono>
#include <cstddef>
#include <format>
#include <future>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

namespace validator_data {
static auto const kPublicKey = "nHBt9fsb4849WmZiCds4r5TXyBeQjqnH5kzPtqgMAQMgi39YZRPa";

static auto const kToken =
    "eyJ2YWxpZGF0aW9uX3NlY3JldF9rZXkiOiI5ZWQ0NWY4NjYyNDFjYzE4YTI3NDdiNT\n"
    "QzODdjMDYyNTkwNzk3MmY0ZTcxOTAyMzFmYWE5Mzc0NTdmYTlkYWY2IiwibWFuaWZl\n"
    "c3QiOiJKQUFBQUFGeEllMUZ0d21pbXZHdEgyaUNjTUpxQzlnVkZLaWxHZncxL3ZDeE\n"
    "hYWExwbGMyR25NaEFrRTFhZ3FYeEJ3RHdEYklENk9NU1l1TTBGREFscEFnTms4U0tG\n"
    "bjdNTzJmZGtjd1JRSWhBT25ndTlzQUtxWFlvdUorbDJWMFcrc0FPa1ZCK1pSUzZQU2\n"
    "hsSkFmVXNYZkFpQnNWSkdlc2FhZE9KYy9hQVpva1MxdnltR21WcmxIUEtXWDNZeXd1\n"
    "NmluOEhBU1FLUHVnQkQ2N2tNYVJGR3ZtcEFUSGxHS0pkdkRGbFdQWXk1QXFEZWRGdj\n"
    "VUSmEydzBpMjFlcTNNWXl3TFZKWm5GT3I3QzBrdzJBaVR6U0NqSXpkaXRROD0ifQ==\n";
}  // namespace validator_data

class ServerInfo_test : public beast::unit_test::Suite
{
public:
    static std::unique_ptr<Config>
    makeValidatorConfig()
    {
        auto p = std::make_unique<Config>();
        auto const toLoad = std::format(
            R"xrpldConfig(
[validator_token]
{}

[validators]
{}

[port_grpc]
ip = 0.0.0.0
port = 50051

[port_admin]
ip = 0.0.0.0
port = 50052
protocol = wss2
admin = 127.0.0.1
)xrpldConfig",
            validator_data::kToken,
            validator_data::kPublicKey);

        p->loadFromString(toLoad);

        setupConfigForUnitTests(*p);

        return p;
    }

    // The human-readable server_info: through the RPC for an admin, and from
    // NetworkOPs with the admin flag clear for any other caller.
    static json::Value
    serverInfo(jtx::Env& env, bool admin)
    {
        if (admin)
            return env.rpc("server_info")[jss::result][jss::info];
        return env.app().getOPs().getServerInfo(true, false, false);
    }

    void
    testServerInfo()
    {
        testcase("server_info");

        using namespace test::jtx;

        {
            Env env(*this);
            auto const serverinfo = env.rpc("server_info");
            BEAST_EXPECT(serverinfo.isMember(jss::result));
            auto const& result = serverinfo[jss::result];
            BEAST_EXPECT(!result.isMember(jss::error));
            BEAST_EXPECT(result[jss::status] == "success");
            BEAST_EXPECT(result.isMember(jss::info));
            auto const& info = result[jss::info];
            BEAST_EXPECT(info.isMember(jss::build_version));
            // Git info is not guaranteed to be present
            if (info.isMember(jss::git))
            {
                auto const& git = info[jss::git];
                BEAST_EXPECT(git.isMember(jss::hash) || git.isMember(jss::branch));
                BEAST_EXPECT(
                    !git.isMember(jss::hash) ||
                    (git[jss::hash].isString() && git[jss::hash].asString().size() == 40));
                BEAST_EXPECT(
                    !git.isMember(jss::branch) ||
                    (git[jss::branch].isString() && !git[jss::branch].asString().empty()));
            }
        }

        {
            Env env(*this);

            // Call NetworkOPs directly and set the admin flag to false.
            auto const result = env.app().getOPs().getServerInfo(true, false, false);
            // Expect that the admin ports are not included in the result.
            auto const& ports = result[jss::ports];
            BEAST_EXPECT(ports.isArray() && ports.size() == 0);
            // Expect that git info is absent
            BEAST_EXPECT(!result.isMember(jss::git));
        }

        {
            Env env(*this, makeValidatorConfig());
            auto const& config = env.app().config();

            auto const rpcPort = config[Sections::kPortRpc].get<unsigned int>(Keys::kPort);
            auto const grpcPort = config[Sections::kPortGrpc].get<unsigned int>(Keys::kPort);
            auto const wsPort = config[Sections::kPortWs].get<unsigned int>(Keys::kPort);
            BEAST_EXPECT(grpcPort);
            BEAST_EXPECT(rpcPort);
            BEAST_EXPECT(wsPort);

            auto const result = env.rpc("server_info");
            BEAST_EXPECT(!result[jss::result].isMember(jss::error));
            BEAST_EXPECT(result[jss::result][jss::status] == "success");
            BEAST_EXPECT(result[jss::result].isMember(jss::info));
            BEAST_EXPECT(
                result[jss::result][jss::info][jss::pubkey_validator] ==
                validator_data::kPublicKey);

            auto const& ports = result[jss::result][jss::info][jss::ports];
            BEAST_EXPECT(ports.isArray() && ports.size() == 3);
            for (auto const& port : ports)
            {
                auto const& proto = port[jss::protocol];
                BEAST_EXPECT(proto.isArray());
                auto const p = port[jss::port].asUInt();
                BEAST_EXPECT(p == rpcPort || p == wsPort || p == grpcPort);
                if (p == grpcPort)
                {
                    BEAST_EXPECT(proto.size() == 1);
                    BEAST_EXPECT(proto[0u].asString() == "grpc");
                }
                if (p == rpcPort)
                {
                    BEAST_EXPECT(proto.size() == 2);
                    BEAST_EXPECT(proto[0u].asString() == "http");
                    BEAST_EXPECT(proto[1u].asString() == "ws2");
                }
                if (p == wsPort)
                {
                    BEAST_EXPECT(proto.size() == 1);
                    BEAST_EXPECT(proto[0u].asString() == "ws");
                }
            }
        }
    }
    void
    testLogLevelParameterTypes()
    {
        testcase("log_level parameter types");

        using namespace test::jtx;

        Env env(*this);

        auto const testInvalidParams = [&](json::Value const& params) {
            auto const result = env.rpc("json", "log_level", to_string(params))[jss::result];

            BEAST_EXPECT(result[jss::error] == "invalidParams");
        };

        json::Value invalidSeverity(json::ValueType::Object);
        invalidSeverity[jss::severity] = 5;
        testInvalidParams(invalidSeverity);

        json::Value invalidPartition(json::ValueType::Object);
        invalidPartition[jss::severity] = "warn";
        invalidPartition[jss::partition] = 5;
        testInvalidParams(invalidPartition);
    }
    void
    testConfigFields()
    {
        testcase("Config fields");

        using namespace test::jtx;

        {
            // A configured domain and network id are shown to every caller,
            // and so is a server that waits for a ledger from the network.
            Env env{*this, envconfig([](std::unique_ptr<Config> cfg) {
                        cfg->serverDomain = "example.com";
                        cfg->networkId = 21337;
                        cfg->legacy(Sections::kNetworkId, "21337");
                        return cfg;
                    })};

            for (bool const admin : {true, false})
            {
                auto const info = serverInfo(env, admin);
                BEAST_EXPECTS(info[jss::server_domain] == "example.com", to_string(info));
                BEAST_EXPECTS(info[jss::network_id].asUInt() == 21337, to_string(info));
                BEAST_EXPECTS(!info.isMember(jss::network_ledger), to_string(info));
            }

            env.app().getOPs().setNeedNetworkLedger();
            for (bool const admin : {true, false})
            {
                auto const info = serverInfo(env, admin);
                BEAST_EXPECTS(info[jss::network_ledger] == "waiting", to_string(info));
            }
        }
        {
            // Without them, neither field is present.
            Env env{*this};
            for (bool const admin : {true, false})
            {
                auto const info = serverInfo(env, admin);
                BEAST_EXPECTS(!info.isMember(jss::server_domain), to_string(info));
                BEAST_EXPECTS(!info.isMember(jss::network_id), to_string(info));
            }
        }

        // The node size is shown by its name, and only to an admin.
        struct NodeSize
        {
            std::size_t size;
            char const* name;
        };
        NodeSize const nodeSizes[] = {
            {.size = 1, .name = "small"},
            {.size = 2, .name = "medium"},
            {.size = 3, .name = "large"},
            {.size = 4, .name = "huge"},
        };
        for (auto const& nodeSize : nodeSizes)
        {
            Env env{*this, envconfig([&nodeSize](std::unique_ptr<Config> cfg) {
                        cfg->nodeSize = nodeSize.size;
                        return cfg;
                    })};

            auto const admin = serverInfo(env, true);
            BEAST_EXPECTS(admin[jss::node_size] == nodeSize.name, to_string(admin));
            auto const other = serverInfo(env, false);
            BEAST_EXPECTS(!other.isMember(jss::node_size), to_string(other));
        }
    }

    void
    testValidatorListExpiry()
    {
        testcase("Validator list expiry");

        using namespace test::jtx;
        using namespace std::chrono_literals;

        std::vector<TrustedPublisherServer::Validator> const validators = {
            TrustedPublisherServer::randomValidator(),
            TrustedPublisherServer::randomValidator(),
        };
        BasicApp worker{1};
        NetClock::time_point const validUntil{3600s};
        auto const server =
            makeTrustedPublisherServer(worker.getIoContext(), validators, validUntil, {});
        std::stringstream uri;
        uri << "http://" << server->localEndpoint() << "/validators";
        auto const siteURI = uri.str();

        Env env{
            *this,
            envconfig([&](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidatorListSites).append(siteURI);
                cfg->section(Sections::kValidatorListKeys)
                    .append(strHex(server->publisherPublic()));
                return cfg;
            }),
        };
        env.app().getValidatorSites().start();
        env.app().getValidatorSites().join();

        // The list is valid until a time that the clock has not reached.
        {
            auto const info = serverInfo(env, true);
            BEAST_EXPECTS(
                info[jss::validator_list][jss::expiration] == to_string(validUntil),
                to_string(info));
            BEAST_EXPECTS(info[jss::validator_list][jss::status] == "active", to_string(info));
            BEAST_EXPECTS(info[jss::validator_list][jss::count].asUInt() == 1, to_string(info));
        }

        // At that time the list is expired.
        env.timeKeeper().set(validUntil);
        {
            auto const info = serverInfo(env, true);
            BEAST_EXPECTS(
                info[jss::validator_list][jss::expiration] == to_string(validUntil),
                to_string(info));
            BEAST_EXPECTS(info[jss::validator_list][jss::status] == "expired", to_string(info));
        }

        // The validator list is for an admin only.
        {
            auto const info = serverInfo(env, false);
            BEAST_EXPECTS(!info.isMember(jss::validator_list), to_string(info));
        }
    }

    void
    testValidatorAndCounters()
    {
        testcase("Validator key and counters");

        using namespace test::jtx;

        {
            // A validator shows its master key to an admin. The counters are
            // shown to the caller that asks for them.
            Env env{*this, makeValidatorConfig()};

            json::Value params;
            params[jss::counters] = true;
            auto const admin =
                env.rpc("json", "server_info", to_string(params))[jss::result][jss::info];
            BEAST_EXPECTS(
                admin[jss::pubkey_validator] == validator_data::kPublicKey, to_string(admin));

            auto const other = env.app().getOPs().getServerInfo(true, false, true);
            BEAST_EXPECTS(!other.isMember(jss::pubkey_validator), to_string(other));

            for (auto const& info : {admin, other})
            {
                BEAST_EXPECTS(info[jss::counters].isObject(), to_string(info));
                BEAST_EXPECTS(
                    info[jss::counters][jss::nodestore].isMember(jss::node_reads_total),
                    to_string(info));
                BEAST_EXPECTS(info[jss::current_activities].isObject(), to_string(info));
            }
        }
        {
            // A server that is not a validator has no key to show, and a
            // request without counters gets none.
            Env env{*this};

            auto const admin = serverInfo(env, true);
            BEAST_EXPECTS(admin[jss::pubkey_validator] == "none", to_string(admin));
            auto const other = serverInfo(env, false);
            BEAST_EXPECTS(!other.isMember(jss::pubkey_validator), to_string(other));

            for (auto const& info : {admin, other})
            {
                BEAST_EXPECTS(!info.isMember(jss::counters), to_string(info));
                BEAST_EXPECTS(!info.isMember(jss::current_activities), to_string(info));
            }
        }
    }

    void
    testLoadFactors()
    {
        testcase("Load factors");

        using namespace test::jtx;

        // Three transactions fit in an open ledger at the base fee, and the
        // queue holds two ledgers of them, which is six transactions.
        Env env{*this, makeConfig({{Keys::kMinimumTxnInLedgerStandalone, "3"}})};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const charlie{"charlie"};
        Account const daria{"daria"};
        Account const elmo{"elmo"};
        Account const fred{"fred"};
        env.fund(XRP(50'000), noripple(alice, bob, charlie));
        env.close();
        env.fund(XRP(50'000), noripple(daria, elmo, fred));
        env.close();

        // An open ledger below its limit has no fee escalation to show.
        for (bool const admin : {true, false})
        {
            auto const info = serverInfo(env, admin);
            BEAST_EXPECTS(info[jss::load_factor].asDouble() == 1, to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_server), to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_fee_escalation), to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_fee_queue), to_string(info));
        }

        // These four transactions are in one open ledger. The fourth passes
        // the limit of three, so the fee level of the next one is the
        // multiplier 128'000 times 4 * 4 / (3 * 3), which is 227'555. The
        // reference level is 256, and 227'555 / 256 is 888.88671875.
        env(noop(alice));
        env(noop(bob));
        env(noop(charlie));
        env(noop(daria));
        {
            // An admin sees the escalation. The fee factor of the server
            // itself is still 1.
            auto const info = serverInfo(env, true);
            BEAST_EXPECTS(info[jss::load_factor].asDouble() == 888.88671875, to_string(info));
            BEAST_EXPECTS(info[jss::load_factor_server].asDouble() == 1, to_string(info));
            BEAST_EXPECTS(
                info[jss::load_factor_fee_escalation].asDouble() == 888.88671875, to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_fee_queue), to_string(info));
        }
        {
            // For any other caller the escalation is the load factor, and
            // it is not shown twice.
            auto const info = serverInfo(env, false);
            BEAST_EXPECTS(info[jss::load_factor].asDouble() == 888.88671875, to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_fee_escalation), to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_fee_queue), to_string(info));
        }

        // Six transactions at the base fee fill the queue. The next one
        // must pay more than the level 256 of the cheapest of them: 257,
        // and 257 / 256 is 1.00390625.
        for (auto const& account : {alice, bob, charlie, daria, elmo, fred})
            env(noop(account), Ter(terQUEUED));
        for (bool const admin : {true, false})
        {
            auto const info = serverInfo(env, admin);
            BEAST_EXPECTS(
                info[jss::load_factor_fee_queue].asDouble() == 1.00390625, to_string(info));
        }

        // The load base is 256, so a cluster fee of 512 is a factor of 2,
        // which only an admin sees.
        env.app().getFeeTrack().setClusterFee(512);
        {
            auto const info = serverInfo(env, true);
            BEAST_EXPECTS(info[jss::load_factor_cluster].asDouble() == 2, to_string(info));
            BEAST_EXPECTS(info[jss::load_factor_server].asDouble() == 2, to_string(info));
        }
        {
            auto const info = serverInfo(env, false);
            BEAST_EXPECTS(!info.isMember(jss::load_factor_cluster), to_string(info));
            BEAST_EXPECTS(info[jss::load_factor_server].asDouble() == 2, to_string(info));
        }

        // A cluster fee of 256'000 is a factor of 1'000, above the
        // escalation. The escalation is then not the load factor, and every
        // caller sees it.
        env.app().getFeeTrack().setClusterFee(256'000);
        for (bool const admin : {true, false})
        {
            auto const info = serverInfo(env, admin);
            BEAST_EXPECTS(info[jss::load_factor].asDouble() == 1'000, to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::load_factor_server), to_string(info));
            BEAST_EXPECTS(
                info[jss::load_factor_fee_escalation].asDouble() == 888.88671875, to_string(info));
        }
    }

    void
    testSmartEscrowFieldsAndOffset()
    {
        testcase("SmartEscrow fields and close time offset");

        using namespace test::jtx;
        using namespace std::chrono_literals;

        // SmartEscrow is one of the amendments of a default Env. No fee
        // vote changed the limits, so they are the protocol defaults.
        Env env{*this};
        env.close();

        auto const checkLimits = [this](json::Value const& ledger) {
            BEAST_EXPECTS(ledger[jss::gas_limit].asUInt() == 1'000'000, to_string(ledger));
            BEAST_EXPECTS(ledger[jss::bytecode_size_limit].asUInt() == 100'000, to_string(ledger));
            BEAST_EXPECTS(ledger[jss::gas_price].asUInt() == 1'000'000, to_string(ledger));
        };

        // The machine-readable form, as an admin.
        checkLimits(env.rpc("server_state")[jss::result][jss::state][jss::validated_ledger]);

        // The human-readable form, as any other caller. It gives no close
        // time offset while the offset is under one minute.
        {
            auto const ledger = serverInfo(env, false)[jss::validated_ledger];
            checkLimits(ledger);
            BEAST_EXPECTS(!ledger.isMember(jss::close_time_offset), to_string(ledger));
        }

        // One adjustment moves the offset by a quarter of the difference,
        // rounded up: (360 + 3) / 4 is 90 seconds.
        env.timeKeeper().adjustCloseTime(360s);
        for (bool const admin : {true, false})
        {
            auto const ledger = serverInfo(env, admin)[jss::validated_ledger];
            BEAST_EXPECTS(ledger[jss::close_time_offset].asUInt() == 90, to_string(ledger));
        }
    }

    void
    testPublishedLedger()
    {
        testcase("Published ledger");

        using namespace test::jtx;
        using namespace std::chrono_literals;

        Env env{*this};
        auto const validated = env.closed()->header().seq;

        // The published ledger is the validated ledger, and is not shown.
        for (bool const admin : {true, false})
        {
            auto const info = serverInfo(env, admin);
            BEAST_EXPECTS(
                info[jss::validated_ledger][jss::seq].asUInt() == validated, to_string(info));
            BEAST_EXPECTS(!info.isMember(jss::published_ledger), to_string(info));
        }

        // A job publishes a ledger, and a standalone server has one job
        // thread. Hold that thread, then close a ledger without the RPC,
        // which needs the thread too.
        std::promise<void> started;
        std::promise<void> release;
        std::shared_future<void> const released{release.get_future()};
        if (!BEAST_EXPECT(
                env.app().getJobQueue().addJob(JtClient, "HoldJobThread", [&started, released] {
                    started.set_value();
                    released.wait();
                })))
            return;
        started.get_future().wait();

        env.close(env.now() + 5s, 0ms);
        auto const admin = env.app().getOPs().getServerInfo(true, true, false);
        auto const other = env.app().getOPs().getServerInfo(true, false, false);
        release.set_value();

        // The new ledger is validated and the one before it is still the
        // published ledger.
        for (auto const& info : {admin, other})
        {
            BEAST_EXPECTS(
                info[jss::validated_ledger][jss::seq].asUInt() == validated + 1, to_string(info));
            BEAST_EXPECTS(info[jss::published_ledger].asUInt() == validated, to_string(info));
        }
    }

    void
    testPorts()
    {
        testcase("Ports");

        using namespace test::jtx;

        // The protocols of each listed port, joined with commas.
        auto const protocolsOf = [](json::Value const& info) {
            std::multiset<std::string> result;
            for (auto const& port : info[jss::ports])
            {
                std::string protocols;
                for (auto const& protocol : port[jss::protocol])
                    protocols += (protocols.empty() ? "" : ",") + protocol.asString();
                result.insert(protocols);
            }
            return result;
        };

        {
            auto const addPort =
                [](Config& cfg, std::string const& name, std::string const& protocol) {
                    cfg[Sections::kServer].append(name);
                    cfg[name].set(Keys::kIp, getEnvLocalhostAddr());
                    cfg[name].set(Keys::kPort, "0");
                    cfg[name].set(Keys::kProtocol, protocol);
                };
            Env env{*this, envconfig([&addPort](std::unique_ptr<Config> cfg) {
                        // A port with no admin setting.
                        addPort(*cfg, "port_open", "ws2");
                        // Ports with one admin setting each: an IPv6 admin
                        // address, an admin user and an admin password.
                        addPort(*cfg, "port_admin_v6", "http,ws");
                        (*cfg)["port_admin_v6"].set(Keys::kAdmin, "::1/128");
                        addPort(*cfg, "port_admin_user", "http");
                        (*cfg)["port_admin_user"].set(Keys::kAdminUser, "user");
                        addPort(*cfg, "port_admin_password", "ws,ws2");
                        (*cfg)["port_admin_password"].set(Keys::kAdminPassword, "password");
                        // A port whose only protocol is not one that
                        // server_info lists.
                        addPort(*cfg, "port_other", "other");
                        // A gRPC section with a port and no address starts
                        // no gRPC server.
                        (*cfg)[Sections::kPortGrpc].set(Keys::kPort, "0");
                        return cfg;
                    })};

            // An admin sees every port that has a listed protocol: the
            // RPC and WebSocket ports of the test configuration and four
            // of the five ports added here.
            auto const admin = protocolsOf(serverInfo(env, true));
            std::multiset<std::string> const expectedAdmin{
                "http,ws2", "ws", "ws2", "http,ws", "http", "ws,ws2"};
            BEAST_EXPECTS(admin == expectedAdmin, to_string(serverInfo(env, true)[jss::ports]));

            // Any other caller sees only the port with no admin setting.
            auto const other = protocolsOf(serverInfo(env, false));
            std::multiset<std::string> const expectedOther{"ws2"};
            BEAST_EXPECTS(other == expectedOther, to_string(serverInfo(env, false)[jss::ports]));
        }
        {
            // A gRPC section with an address and a port is listed.
            Env env{*this, envconfig(addGrpcConfig)};
            auto const admin = protocolsOf(serverInfo(env, true));
            std::multiset<std::string> const expectedAdmin{"http,ws2", "ws", "grpc"};
            BEAST_EXPECTS(admin == expectedAdmin, to_string(serverInfo(env, true)[jss::ports]));
        }
    }

    void
    run() override
    {
        testServerInfo();
        testLogLevelParameterTypes();
        testConfigFields();
        testValidatorListExpiry();
        testValidatorAndCounters();
        testLoadFactors();
        testSmartEscrowFieldsAndOffset();
        testPublishedLedger();
        testPorts();
    }
};

BEAST_DEFINE_TESTSUITE(ServerInfo, rpc, xrpl);

}  // namespace xrpl::test
