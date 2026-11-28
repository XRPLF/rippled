#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/ThrowingLogs.h>
#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/SecretFilter.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Consumer.h>

#include <array>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::test {

class SecretMasking_test : public beast::unit_test::Suite
{
    /**
     * @return The member `secret` with the mask in place of its value, as a
     *         log line has it.
     */
    [[nodiscard]] static std::string
    maskedSecret()
    {
        return std::format(R"("secret":"{}")", rpc::kSecretMask);
    }

    /**
     * Sends `ping` on the HTTP and on the WebSocket transport, and checks
     * that the server serves each request.
     *
     * @param env The environment that runs the server.
     * @param params The parameters of each request.
     */
    void
    pingOnBothTransports(jtx::Env& env, json::Value const& params)
    {
        auto const reply = post(env, makeRequest("ping", params)).json;
        BEAST_EXPECT(reply[jss::result][jss::status] == jss::success);

        json::Value frame(params);
        frame[jss::command] = "ping";
        BEAST_EXPECT(exchangeWS(*this, env, frame)[jss::status] == jss::success);
    }

    /**
     * Checks that each secret field of an echoed object holds the mask.
     *
     * @param echoed The object that the server returned.
     * @param label Names the case in a failure.
     */
    void
    expectEachSecretMasked(json::Value const& echoed, std::string_view label)
    {
        for (auto const field : rpc::kSecretFields)
        {
            auto const name = std::string{field};
            BEAST_EXPECTS(echoed[name] == rpc::kSecretMask, std::format("{}: {}", label, name));
        }
    }

    void
    testEchoedRequestsAreMasked()
    {
        testcase("Echoed requests have their secrets masked");

        using namespace jtx;
        Env env{*this};

        json::Value secrets(json::ValueType::Object);
        for (auto const field : rpc::kSecretFields)
            secrets[std::string{field}] = "sensitive";

        // An `id` that is an object is returned too, with a secret field inside it masked.
        json::Value id(json::ValueType::Object);
        id[jss::seed] = kSensitiveSeed;
        id["n"] = 7;
        auto const expectMaskedId = [this](json::Value const& echoed, std::string const& label) {
            BEAST_EXPECTS(echoed[jss::seed] == rpc::kSecretMask, label);
            BEAST_EXPECTS(echoed["n"] == 7, label);
        };

        // The default envelope returns the request with an error.
        {
            auto params = secrets;
            params[jss::ripplerpc] = rpc::kRippleRpcVersion1;
            params[jss::id] = id;
            auto const reply = post(env, makeRequest("sign", params));
            expectEachSecretMasked(reply.json[jss::result][jss::request], "HTTP");
            expectMaskedId(reply.json[jss::id], "HTTP id");
            expectMaskedId(reply.json[jss::result][jss::request][jss::id], "HTTP echoed id");
            BEAST_EXPECT(!reply.body.contains("sensitive"));
            BEAST_EXPECT(!reply.body.contains(kSensitiveSeed));
        }

        // A WebSocket request that names no command is returned with the error.
        {
            auto frame = secrets;
            frame[jss::id] = id;
            auto const reply = exchangeWS(*this, env, frame);
            expectEachSecretMasked(reply[jss::request], "WebSocket");
            expectMaskedId(reply[jss::id], "WebSocket id");
            expectMaskedId(reply[jss::request][jss::id], "WebSocket echoed id");
            BEAST_EXPECT(!to_string(reply).contains("sensitive"));
            BEAST_EXPECT(!to_string(reply).contains(kSensitiveSeed));
        }

        // A batch entry that names no method is returned whole, with the secrets inside
        // `params`. A lone request with no method is answered with plain text.
        {
            auto params = secrets;
            params[jss::account] = "rSomeAccount";

            json::Value entry;
            entry[jss::id] = 2;
            entry[jss::params] = json::ValueType::Array;
            entry[jss::params][0u] = params;

            auto const posted = post(env, makeBatch({entry}));
            for (auto const& element : expectEntries(*this, posted, 1))
            {
                auto const& echoedParams = element[jss::params];
                if (!BEAST_EXPECTS(echoedParams.isArray() && echoedParams.size() == 1, posted.body))
                    continue;
                auto const& echoed = echoedParams[0u];
                expectEachSecretMasked(echoed, "batch");

                // The other members of the request are returned as sent.
                BEAST_EXPECT(echoed[jss::account] == "rSomeAccount");
                BEAST_EXPECT(element[jss::id] == 2);
            }
            BEAST_EXPECT(!posted.body.contains("sensitive"));
        }
    }

    void
    testBatchEarlyErrorsAreMasked()
    {
        testcase("Batch early errors echo the entry masked");

        using namespace jtx;
        Env env{*this};
        Env publicEnv{*this, envconfig(noAdmin)};

        json::Value secrets(json::ValueType::Object);
        for (auto const field : rpc::kSecretFields)
        {
            auto const name = std::string{field};
            secrets[name] = std::format("sensitive-{}", name);
        }

        auto const withMethod = [&secrets](json::Value const& method) {
            json::Value entry = secrets;
            entry[jss::method] = method;
            return entry;
        };

        json::Value notAnObject(json::ValueType::Array);
        notAnObject.append(secrets);
        json::Value invalidVersion = withMethod("ping");
        invalidVersion[jss::api_version] = "invalid";
        json::Value nonStringRippleRpc = withMethod("ping");
        nonStringRippleRpc[jss::ripplerpc] = 1;
        json::Value unsupportedRippleRpc = withMethod("ping");
        unsupportedRippleRpc[jss::ripplerpc] = "10.0";

        // Returns the echoed entry of a reply element, by value.
        using Locate = json::Value (*)(json::Value const&);
        Locate const underRequest = [](json::Value const& element) {
            return element[jss::request];
        };
        Locate const underRequestArray = [](json::Value const& element) {
            // An echo of another shape gives null, so that each check fails with a line.
            auto const& request = element[jss::request];
            return request.isArray() && request.size() == 1 ? request[0u] : json::Value{};
        };

        struct Case
        {
            std::string_view name;
            Env& env;
            json::Value entry;
            // The default is the element itself.
            Locate echo = [](json::Value const& element) { return element; };
            // The consumer is put over the drop threshold first, and the sibling is rejected too.
            bool overloaded = false;
        };
        std::vector<Case> const cases{
            {
                .name = "entry is not an object",
                .env = env,
                .entry = notAnObject,
                .echo = underRequestArray,
            },
            {
                .name = "invalid api_version",
                .env = env,
                .entry = invalidVersion,
                .echo = underRequest,
            },
            {.name = "forbidden", .env = publicEnv, .entry = withMethod("stop")},
            {
                .name = "overloaded",
                .env = publicEnv,
                .entry = withMethod("ping"),
                .overloaded = true,
            },
            {.name = "null method", .env = env, .entry = withMethod(json::Value{})},
            {.name = "method is not a string", .env = env, .entry = withMethod(1)},
            {.name = "method is empty", .env = env, .entry = withMethod("")},
            {.name = "ripplerpc is not a string", .env = env, .entry = nonStringRippleRpc},
            {
                .name = "ripplerpc is not a supported version",
                .env = env,
                .entry = unsupportedRippleRpc,
            },
        };

        // Held for the rest of the loop, so that the balance that it carries is not released.
        std::optional<resource::Consumer> usage;

        for (auto const& c : cases)
        {
            // The sibling shows that the rejection is confined to its own entry.
            json::Value ping;
            ping[jss::method] = "ping";

            if (c.overloaded)
                usage = overloadEndpoint(c.env);

            auto const posted = post(c.env, makeBatch({c.entry, ping}));
            auto const& reply = expectEntries(*this, posted, 2, c.name);

            expectEachSecretMasked(c.echo(reply[0u]), c.name);
            BEAST_EXPECTS(
                !posted.body.contains("sensitive-"), std::format("{}: {}", c.name, posted.body));
            if (!c.overloaded)
            {
                BEAST_EXPECTS(
                    reply[1u][jss::result][jss::status] == jss::success,
                    std::format("{}: {}", c.name, to_string(reply[1u])));
            }
        }
    }

    void
    testARejectedEntryDoesNotStopItsSibling()
    {
        testcase("A rejected batch entry is echoed masked and its sibling runs");

        using namespace jtx;
        Env env{*this};

        json::Value wallet;
        wallet[jss::method] = "wallet_propose";
        wallet[jss::passphrase] = kPassphrase;
        json::Value rejected = wallet;
        rejected[jss::api_version] = "invalid";

        auto const posted = post(env, makeBatch({rejected, wallet}));
        auto const& reply = expectEntries(*this, posted, 2);

        // The sibling runs with the passphrase, and the client receives its key.
        BEAST_EXPECTS(reply[0u][jss::request][jss::passphrase] == rpc::kSecretMask, posted.body);
        BEAST_EXPECTS(reply[1u][jss::result][jss::master_seed] == kSensitiveSeed, posted.body);
        BEAST_EXPECTS(
            reply[1u][jss::result][jss::account_id] == Account::kMaster.human(), posted.body);
    }

    void
    testAnUnparsableFrameIsAnsweredByItsSize()
    {
        testcase("A WebSocket frame that is not a JSON object is answered by its size");

        using namespace jtx;
        Env env{*this};
        RawWebSocket ws{env};

        // The trailing comma makes the frame unparsable.
        auto const frame = std::format(R"({{"command":"submit","secret":"{}",}})", kSensitiveSeed);
        for (auto const& text : {std::string{"NOT JSON"}, frame, std::string{"[1]"}})
        {
            auto const sent = ws.exchange(text);
            json::Value reply;
            if (!BEAST_EXPECTS(sent && json::Reader{}.parse(*sent, reply), text))
                continue;

            BEAST_EXPECTS(reply[jss::type] == jss::error, *sent);
            BEAST_EXPECTS(reply[jss::error] == "jsonInvalid", *sent);
            BEAST_EXPECTS(reply[jss::size] == static_cast<json::UInt>(text.size()), *sent);
            BEAST_EXPECTS(reply.size() == 3, *sent);
            BEAST_EXPECTS(!sent->contains(kSensitiveSeed), *sent);
        }
    }

    void
    testTheLoggedRequestIsMasked()
    {
        testcase("The logged request is masked on each transport");

        using namespace jtx;

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Trace);

            json::Value params(json::ValueType::Object);
            params[jss::secret] = kSensitiveSeed;
            pingOnBothTransports(env, params);
        }

        // Each line that holds the request was written, so an empty capture cannot pass.
        BEAST_EXPECT(logs.contains("Websocket received '"));
        BEAST_EXPECT(logs.contains("Query: \"ping\""));
        BEAST_EXPECT(logs.contains("doRpcCommand:\"ping\":"));
        BEAST_EXPECT(occurrences(logs, "REQUEST:") == 2);
        BEAST_EXPECT(occurrences(logs, "RPC request processing duration = ") == 2);

        BEAST_EXPECT(!logs.contains(kSensitiveSeed));
        BEAST_EXPECT(logs.contains(rpc::kSecretMask));
    }

    void
    testAUrlIsMaskedWithAndWithoutALogin()
    {
        testcase("A url is masked in an echoed request and in the log, with or without a login");

        using namespace jtx;

        for (auto const& url : {
                 std::string{"http://url-host.test:8080/hook?token=url-token"},
                 std::string{"http://url-user:url-pass@url-host.test:8080/hook?token=url-token"},
             })
        {
            std::string logs;
            {
                auto env = capturingEnv(*this, logs, beast::Severity::Trace);

                json::Value params(json::ValueType::Object);
                params[jss::url] = url;

                // A WebSocket request that names no command is returned with the error.
                auto const frame = exchangeWS(*this, env, params);
                BEAST_EXPECTS(frame[jss::request][jss::url] == rpc::kSecretMask, url);
                BEAST_EXPECTS(!to_string(frame).contains("url-"), url);

                // The default envelope returns the request with an error.
                auto const refused = post(env, makeRequest("sign", params));
                BEAST_EXPECTS(
                    refused.json[jss::result][jss::request][jss::url] == rpc::kSecretMask, url);
                BEAST_EXPECTS(!refused.body.contains("url-"), refused.body);

                // The first request builds the subscription and the second one finds it.
                for (auto i = 0; i < 2; ++i)
                {
                    auto const reply = post(env, makeRequest("subscribe", params));
                    BEAST_EXPECTS(reply.json[jss::result][jss::status] == jss::success, reply.body);
                }
            }

            // Each line that holds the request was written, so an empty capture cannot pass.
            BEAST_EXPECTS(occurrences(logs, "REQUEST:") == 3, url);
            BEAST_EXPECTS(logs.contains(rpc::kSecretMask), url);

            // The handler names the host and the port of the URL.
            BEAST_EXPECTS(logs.contains("doSubscribe: building: url-host.test:8080"), url);
            BEAST_EXPECTS(logs.contains("doSubscribe: reusing: url-host.test:8080"), url);

            // The subscription names the host and the port of the URL.
            BEAST_EXPECTS(
                logs.contains("rpc_call::fromNetwork sub: ip=url-host.test port=8080"), url);

            // No line has the scheme, the login, the path or the query beside the host.
            BEAST_EXPECTS(!logs.contains("://"), url);
            BEAST_EXPECTS(!logs.contains("8080/"), url);
            BEAST_EXPECTS(!logs.contains("/hook"), url);
            BEAST_EXPECTS(!logs.contains("url-token"), url);
            BEAST_EXPECTS(!logs.contains("url-user"), url);
            BEAST_EXPECTS(!logs.contains("url-pass"), url);
        }
    }

    void
    testALoggedRequestIsOneCappedLine()
    {
        testcase("A logged request is one compact line that is cut at the line limit");

        using namespace jtx;

        // The members are written in the order of their names, so the cut is inside the filler
        // and before the tail marker.
        static constexpr auto kTailMarker = "PastTheCutMarker";

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Trace);

            json::Value params(json::ValueType::Object);
            params[jss::secret] = kSensitiveSeed;
            params["zfiller"] = std::string(Logs::kMaximumMessageCharacters, 'z');
            params["zzztail"] = kTailMarker;
            pingOnBothTransports(env, params);
        }

        // The request is in the compact form, with the mask, in a line of each transport.
        auto const request = std::format(R"({{"command":"ping",{},)", maskedSecret());
        BEAST_EXPECT(logs.contains(std::format("Websocket received '{}", request)));
        BEAST_EXPECT(logs.contains(std::format(R"(doRpcCommand:"ping":{})", request)));
        BEAST_EXPECT(!logs.contains(kSensitiveSeed));

        // No line has the tail marker, so each line that holds the request is cut.
        BEAST_EXPECT(!logs.contains(kTailMarker));
    }

    void
    testARejectedRequestIsLoggedWithItsReason()
    {
        testcase("A rejected request is logged with its reason");

        using namespace jtx;

        struct Case
        {
            std::string_view body;
            unsigned status;
            std::string_view text;
            // The consumer is put over the drop threshold first, on a port with no admin.
            bool overloaded = false;
        };
        static constexpr auto kCases = std::to_array<Case>({
            {.body = R"({"invalid":1})", .status = 400, .text = "Null method"},
            {
                .body = R"({"method":"ping","params":[{"ripplerpc":1}]})",
                .status = 400,
                .text = "ripplerpc is not a string",
            },
            {
                .body = R"({"method":"ping"})",
                .status = 503,
                .text = "Server is overloaded",
                .overloaded = true,
            },
        });

        for (auto const& c : kCases)
        {
            auto const label = std::string{c.text};

            std::string logs;
            {
                auto env = capturingEnv(
                    *this,
                    logs,
                    beast::Severity::Trace,
                    c.overloaded ? envconfig(noAdmin) : envconfig());
                std::optional<resource::Consumer> usage;
                if (c.overloaded)
                    usage = overloadEndpoint(env);

                auto const reply = postText(env, std::string{c.body});
                BEAST_EXPECTS(static_cast<unsigned>(reply.status) == c.status, label);
                BEAST_EXPECTS(reply.body == std::format("{}\r\n", c.text), label);
            }

            auto const line = std::format("HTTP Reply {} {}", c.status, c.text);
            BEAST_EXPECTS(occurrences(logs, line) == 1, label);
        }
    }

    void
    testAParseFailureIsLoggedWithoutTheRequest()
    {
        testcase("A parse failure is logged without the request");

        using namespace jtx;

        // The message of the parser quotes the name of a member that appears twice.
        static constexpr auto kMarker = "8675309424242";

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Trace);

            auto const reply =
                postText(env, std::format(R"({{"{}": 1, "{}": 2}})", kMarker, kMarker));

            // The client receives the message of the parser, which holds the marker.
            BEAST_EXPECT(reply.status == kBadRequest);
            BEAST_EXPECT(reply.body.starts_with("Unable to parse request: "));
            BEAST_EXPECT(reply.body.contains(kMarker));
        }

        // The log line ends at the fixed text, and no line holds the marker.
        BEAST_EXPECT(occurrences(logs, "HTTP Reply 400 Unable to parse request") == 1);
        BEAST_EXPECT(!logs.contains("Unable to parse request:"));
        BEAST_EXPECT(!logs.contains(kMarker));
    }

    void
    testAnExceptionBeforeTheHandlerIsReportedAsInternal()
    {
        testcase(
            "An exception before the handler is reported as internal, with the request masked");

        using namespace jtx;

        // The sink throws at the first trace question after the `doRpcCommand:` line, which is
        // before a handler runs.
        Mutex<ThrowingSinkState> state;
        {
            Env env{
                *this,
                envconfig(),
                std::make_unique<ThrowingLogs>(state, "Server", "doRpcCommand:"),
                beast::Severity::Trace};

            json::Value params(json::ValueType::Object);
            params[jss::secret] = kSensitiveSeed;

            auto const reply = post(env, makeRequest("ping", params));
            auto const& result = reply.json[jss::result];
            BEAST_EXPECTS(result[jss::error] == "internal", reply.body);
            BEAST_EXPECTS(result[jss::error_code] == RpcInternal, reply.body);
            BEAST_EXPECTS(result[jss::request][jss::secret] == rpc::kSecretMask, reply.body);
            BEAST_EXPECT(!reply.body.contains(kSensitiveSeed));
        }

        // The line reports what was thrown and the request, with the secret masked.
        auto const locked = state.lock();
        auto const& errorLines = locked->errorLines;
        BEAST_EXPECTS(
            occurrences(errorLines, "Internal error : journal failed when processing request: ") ==
                1,
            errorLines);
        BEAST_EXPECTS(errorLines.contains(maskedSecret()), errorLines);
        BEAST_EXPECT(!errorLines.contains(kSensitiveSeed));
    }

    void
    testAnExceptionInAWebSocketRequestIsReportedAsInternal()
    {
        testcase(
            "An exception in a WebSocket request is reported as internal, with the request masked");

        using namespace jtx;

        // A WebSocket request uses the journal of the `RPCHandler` partition. The sink throws at
        // its first trace question, which is before a handler runs.
        Mutex<ThrowingSinkState> state;
        {
            Env env{
                *this,
                envconfig(),
                std::make_unique<ThrowingLogs>(state, "RPCHandler"),
                beast::Severity::Trace};

            json::Value frame(json::ValueType::Object);
            frame[jss::command] = "ping";
            frame[jss::id] = 4;
            frame[jss::secret] = kSensitiveSeed;

            state.lock()->arm();
            auto const reply = exchangeWS(*this, env, frame);
            BEAST_EXPECTS(reply[jss::error] == "internal", to_string(reply));
            BEAST_EXPECT(reply[jss::error_code] == RpcInternal);
            BEAST_EXPECT(reply[jss::id] == 4);
            BEAST_EXPECT(reply[jss::request][jss::secret] == rpc::kSecretMask);
            BEAST_EXPECT(!to_string(reply).contains(kSensitiveSeed));
        }

        // The line reports what was thrown and the request, with the secret masked.
        auto const locked = state.lock();
        auto const& errorLines = locked->errorLines;
        BEAST_EXPECTS(
            occurrences(errorLines, "Exception while processing WS: journal failed") == 1,
            errorLines);
        BEAST_EXPECTS(errorLines.contains(maskedSecret()), errorLines);
        BEAST_EXPECT(!errorLines.contains(kSensitiveSeed));
    }

    void
    testStartupCommandsAreMasked()
    {
        testcase("Startup commands and their results are masked in the log");

        using namespace jtx;

        static constexpr auto kStartupPassphrase = "startup-passphrase-marker";
        static constexpr auto kMalformedMarker = "startup-malformed-marker";
        // Too large for any JSON integer, so the parser rejects it.
        static constexpr auto kNumericMarker = "98765432109876543210";

        std::string logs;
        std::string seed;
        {
            Env env{
                *this,
                envconfig([](std::unique_ptr<Config> cfg) {
                    // The test config is quiet, and a quiet server writes neither line.
                    cfg->setupControl(false, false, true);
                    json::Value command(json::ValueType::Object);
                    command[jss::command] = "wallet_propose";
                    command[jss::passphrase] = kStartupPassphrase;
                    cfg->section(Sections::kRpcStartup).append(to_string(command));
                    // A line that does not parse and holds a marker in place of a secret.
                    cfg->section(Sections::kRpcStartup)
                        .append(std::format(R"({{"passphrase": "{})", kMalformedMarker));
                    // A line that does not parse because of the value of a secret.
                    cfg->section(Sections::kRpcStartup)
                        .append(std::format(R"({{"password": {}}})", kNumericMarker));
                    return cfg;
                }),
                std::make_unique<CaptureLogs>(&logs),
                beast::Severity::Fatal};

            json::Value params(json::ValueType::Object);
            params[jss::passphrase] = kStartupPassphrase;
            auto const reply = post(env, makeRequest("wallet_propose", params));
            seed = reply.json[jss::result][jss::master_seed].asString();
        }

        // Both lines were written, so the absence assertions below are not vacuous.
        BEAST_EXPECT(occurrences(logs, "Startup RPC: ") == 1);
        BEAST_EXPECT(logs.contains("Result: "));
        BEAST_EXPECT(logs.contains(rpc::kSecretMask));

        BEAST_EXPECT(!logs.contains(kStartupPassphrase));
        BEAST_EXPECT(!seed.empty());
        BEAST_EXPECT(!logs.contains(seed));

        // A malformed line is reported by its position only, and no command runs for it.
        BEAST_EXPECT(logs.contains("Couldn't parse entry 2 in [rpc_startup]"));
        BEAST_EXPECT(!logs.contains(kMalformedMarker));
        BEAST_EXPECT(logs.contains("Couldn't parse entry 3 in [rpc_startup]"));
        BEAST_EXPECT(!logs.contains(kNumericMarker));
    }

    void
    testCommandNameInALogLineIsQuoted()
    {
        testcase("A command name in a log line is quoted");

        using namespace jtx;

        // A name with a control character is written as one quoted JSON string.
        static constexpr std::string_view kName = "x\ny";
        static constexpr std::string_view kQuoted = R"("x\ny")";

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Trace);

            auto const reply = post(env, makeRequest(kName)).json;
            BEAST_EXPECTS(reply[jss::result][jss::error] == "unknownCmd", to_string(reply));

            json::Value frame(json::ValueType::Object);
            frame[jss::command] = std::string{kName};
            BEAST_EXPECT(exchangeWS(*this, env, frame)[jss::error] == "unknownCmd");
        }

        // Each line that names the command has the name as one quoted, escaped string.
        BEAST_EXPECT(occurrences(logs, std::format("Query: {}", kQuoted)) == 1);
        BEAST_EXPECT(occurrences(logs, std::format("doRpcCommand:{}:", kQuoted)) == 1);
        BEAST_EXPECT(occurrences(logs, std::format("COMMAND:{}", kQuoted)) == 2);
    }

public:
    void
    run() override
    {
        testEchoedRequestsAreMasked();
        testBatchEarlyErrorsAreMasked();
        testARejectedEntryDoesNotStopItsSibling();
        testAnUnparsableFrameIsAnsweredByItsSize();
        testTheLoggedRequestIsMasked();
        testAUrlIsMaskedWithAndWithoutALogin();
        testALoggedRequestIsOneCappedLine();
        testARejectedRequestIsLoggedWithItsReason();
        testAParseFailureIsLoggedWithoutTheRequest();
        testAnExceptionBeforeTheHandlerIsReportedAsInternal();
        testAnExceptionInAWebSocketRequestIsReportedAsInternal();
        testStartupCommandsAreMasked();
        testCommandNameInALogLineIsQuoted();
    }
};

BEAST_DEFINE_TESTSUITE(SecretMasking, rpc, xrpl);

}  // namespace xrpl::test
