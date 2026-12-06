#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/SecretFilter.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>

#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/status.hpp>

#include <cstddef>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

class RequestScreening_test : public beast::unit_test::Suite
{
    // The `X-User` and `X-Forwarded-For` headers that a test sends from a secure gateway.
    static constexpr auto kUser = "xrposhi";
    static constexpr auto kForwardedFor = "203.0.113.9";

    /**
     * A body that the server rejects before it reads a request in it.
     */
    struct UnreadBody
    {
        std::string_view label;
        std::string body;
        std::string_view reason;  ///< The start of the plain text, or the reason of the error.
        bool spec = false;        ///< The reply is a JSON-RPC 2.0 error object.
        json::Int code = rpc::kJsonRpcInvalidRequest;  ///< The code of the error object.
    };

    /**
     * @return Each body that the server rejects before it reads a request.
     */
    [[nodiscard]] static std::vector<UnreadBody>
    unreadBodies()
    {
        // A body that does not parse, or that has only whitespace, is answered with the reason
        // of the reader.
        return {
            UnreadBody{
                .label = "does not parse",
                .body = "{]",
                .reason = "Unable to parse request: ",
            },
            UnreadBody{
                .label = "only whitespace",
                .body = "  \n",
                .reason = "Unable to parse request: ",
            },
            UnreadBody{.label = "no byte", .body = "", .reason = "Unable to parse request: "},
            UnreadBody{
                .label = "above the size limit",
                .body = std::string(rpc::tuning::kMaxRequestSize + 1, ' '),
                .reason = "Request is too large\r\n",
            },
            UnreadBody{.label = "null", .body = "null", .reason = "Request is empty\r\n"},
            UnreadBody{.label = "empty object", .body = "{}", .reason = "Request is empty\r\n"},
            // The refusal of an array is an error object.
            UnreadBody{
                .label = "empty array",
                .body = "[]",
                .reason = "Request is empty",
                .spec = true,
            },
            // The entries are counted before one is read.
            UnreadBody{
                .label = "array with 101 entries",
                .body = to_string(makeArray(std::vector<json::Value>(101, 7))),
                .reason = "Batch has too many entries",
                .spec = true,
            },
            UnreadBody{
                .label = "array that names no version",
                .body = R"([{"method":"ping"},7])",
                .reason = "Batch requires API version 3 or above",
                .spec = true,
            },
            UnreadBody{
                .label = "array at versions 1 and 2",
                .body = R"([{"method":"ping","api_version":1},{"method":"ping","api_version":2}])",
                .reason = "Batch requires API version 3 or above",
                .spec = true,
            },
            UnreadBody{
                .label = "array at a version that is not served and at version 2",
                .body = R"([{"method":"ping","api_version":99},{"method":"ping","api_version":2}])",
                .reason = "Batch requires API version 3 or above",
                .spec = true,
            },
            UnreadBody{
                .label = "array at only a version that is not served",
                .body = R"([{"method":"ping","api_version":99},{"method":"ping"}])",
                .reason = "invalid_API_version",
                .spec = true,
                .code = rpc::kJsonRpcWrongVersion,
            },
            UnreadBody{
                .label = "array at versions 3 and 2",
                .body = R"([{"method":"ping","api_version":3},{"method":"ping","api_version":2}])",
                .reason = "Batch entries name different versions",
                .spec = true,
            },
            UnreadBody{
                .label = "array at versions 2 and 3",
                .body = R"([{"method":"ping","api_version":2},{"method":"ping","api_version":3}])",
                .reason = "Batch entries name different versions",
                .spec = true,
            },
            // An `api_version` in the `params` of one entry refuses the array, with each value.
            UnreadBody{
                .label = "array at version 3 and at version 1 in a params object",
                .body = R"([{"method":"ping","api_version":3},)"
                        R"({"method":"ping","params":{"api_version":1}}])",
                .reason = "Batch entry names api_version in params",
                .spec = true,
            },
            UnreadBody{
                .label = "array at version 3 and at version 3 in a params array",
                .body = R"([{"method":"ping","api_version":3},{"method":"ping","api_version":3,)"
                        R"("params":[{"api_version":3}]},{"method":"ping"}])",
                .reason = "Batch entry names api_version in params",
                .spec = true,
            },
            UnreadBody{
                .label = "array with a version only in a params object",
                .body = R"([{"method":"ping","params":{"api_version":3}}])",
                .reason = "Batch entry names api_version in params",
                .spec = true,
            },
            UnreadBody{
                .label = "batch whose params is not an array",
                .body = R"({"method":"batch","params":7})",
                .reason = "Malformed batch request\r\n",
            },
            UnreadBody{
                .label = "batch with no entry",
                .body = R"({"method":"batch","params":[]})",
                .reason = "Request is empty\r\n",
            },
            UnreadBody{
                .label = "batch with 101 entries",
                .body = to_string(makeBatch(std::vector<json::Value>(101, 7))),
                .reason = "Batch has too many entries\r\n",
            },
            UnreadBody{
                .label = "lone request at a version that is not served",
                .body = R"({"method":"ping","params":[{"api_version":99}]})",
                .reason = "invalid_API_version\r\n",
            },
            UnreadBody{
                .label = "lone request with a top-level version that is not served",
                .body = R"({"method":"ping","api_version":99})",
                .reason = "invalid_API_version\r\n",
            },
            // A body that names a version of 3 or above at its top level is a lone request, also
            // with the method `batch`.
            UnreadBody{
                .label = "batch with a top-level version that is not served",
                .body = R"({"method":"batch","api_version":99,"params":[{"method":"ping"}]})",
                .reason = "invalid_API_version\r\n",
            },
            UnreadBody{
                .label = "batch with a top-level version that is not served and no array",
                .body = R"({"method":"batch","api_version":99,"params":7})",
                .reason = "invalid_API_version\r\n",
            },
            UnreadBody{
                .label = "batch with a top-level version that is not served and no entry",
                .body = R"({"method":"batch","api_version":99,"params":[]})",
                .reason = "invalid_API_version\r\n",
            },
        };
    }

    /**
     * Checks that a reply is the rejection of an unread body.
     *
     * @param reply The reply of the server.
     * @param row The body and the reason expected.
     */
    void
    expectUnread(HttpReply const& reply, UnreadBody const& row)
    {
        BEAST_EXPECTS(reply.status == kBadRequest, std::string{row.label});
        if (row.spec)
        {
            // No body of the table has an `id`.
            expectSpecError(*this, reply.json, row.code, row.reason, row.label);
            BEAST_EXPECTS(memberOf(reply.json, jss::id).isNull(), std::string{row.label});
            return;
        }
        BEAST_EXPECTS(
            reply.body.starts_with(row.reason),
            std::format("{}: expected '{}', got '{}'", row.label, row.reason, reply.body));
    }

    void
    testRipplerpcVersions()
    {
        testcase("Each supported ripplerpc value is served and echoed");

        using namespace jtx;
        Env env{*this};

        // A value that is not a string is refused.
        {
            auto const reply = postAtRippleRpc(env, "ping", 2);
            BEAST_EXPECT(reply.status == kBadRequest);
            BEAST_EXPECT(reply.body == "ripplerpc is not a string\r\n");
        }

        for (auto const version :
             {rpc::kRippleRpcVersion1, rpc::kRippleRpcVersion2, rpc::kRippleRpcVersion3})
        {
            auto const label = std::string{version};
            auto const reply = postAtRippleRpc(env, "ping", label);
            BEAST_EXPECTS(reply.status == kOk, label);
            BEAST_EXPECTS(memberOf(reply.json, jss::ripplerpc) == label, label);
            BEAST_EXPECTS(
                memberOf(memberOf(reply.json, jss::result), jss::status) == jss::success, label);
        }

        // Only an exact match selects an envelope.
        for (auto const version : {"", "2", "2.00", " 2.0", "2.0 ", "4.0"})
        {
            auto const label = std::format("'{}'", version);
            auto const reply = postAtRippleRpc(env, "ping", version);
            BEAST_EXPECTS(reply.status == kBadRequest, label);
            BEAST_EXPECTS(reply.body == "ripplerpc is not a supported version\r\n", label);
        }

        // Each entry of a batch selects its own envelope. The batch has the status 200, also when
        // its last entry is an error in the 3.0 envelope.
        auto const entry = [](int id, std::string_view version, std::string_view method = "ping") {
            json::Value entry(json::ValueType::Object);
            entry[jss::method] = std::string{method};
            entry[jss::ripplerpc] = std::string{version};
            entry[jss::id] = id;
            return entry;
        };
        auto const failing = entry(3, "3.0", "account_info");
        auto const posted =
            post(env, makeBatch({entry(0, "2.0"), entry(1, "abc"), entry(2, "1.0"), failing}));
        auto const& reply = expectEntries(*this, posted, 4);
        BEAST_EXPECT(errorObject(reply[3u])[jss::error] == "invalidParams");
        for (auto const served : {0u, 2u})
        {
            BEAST_EXPECT(
                memberOf(memberOf(reply[served], jss::result), jss::status) == jss::success);
            BEAST_EXPECT(memberOf(reply[served], jss::id) == static_cast<int>(served));
        }
        expectLegacyEntryError(*this, reply[1u], -32602, "ripplerpc is not a supported version");
        BEAST_EXPECT(memberOf(reply[1u], jss::ripplerpc) == "abc");
    }

    void
    testPrivilegedRequestIsNotShed()
    {
        testcase("A privileged request is not shed from an overloaded endpoint");

        using namespace jtx;

        // A request with no privilege is shed.
        {
            Env env{*this, envconfig(noAdmin)};
            auto const usage = overloadEndpoint(env);

            auto const reply = post(env, makeRequest("ping"));
            BEAST_EXPECT(reply.status == boost::beast::http::status::service_unavailable);
            BEAST_EXPECT(reply.body == "Server is overloaded\r\n");
        }

        // A request with the admin role is answered.
        {
            Env env{*this};
            auto const usage = overloadEndpoint(env);

            auto const reply = post(env, makeRequest("ping"));
            BEAST_EXPECT(reply.status == kOk);
            BEAST_EXPECT(memberOf(memberOf(reply.json, jss::result), jss::status) == jss::success);
        }
    }

    void
    testLegacyBatchEntryRejections()
    {
        testcase("A rejected batch entry reports its code, its reason and a copy of the entry");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};

        auto const withMethod = [](json::Value method) {
            json::Value entry(json::ValueType::Object);
            entry[jss::method] = std::move(method);
            return entry;
        };

        auto unservedVersion = withMethod("ping");
        unservedVersion[jss::api_version] = 99;
        unservedVersion[jss::secret] = kSensitiveSeed;

        auto numericRipplerpc = withMethod("ping");
        numericRipplerpc[jss::ripplerpc] = 2;

        auto unsupportedRipplerpc = withMethod("ping");
        unsupportedRipplerpc[jss::ripplerpc] = "2";

        // The codes and the reasons are literals, so that a changed constant fails.
        struct Case
        {
            std::string_view label;
            json::Value entry;
            json::Int code;
            std::string_view message;
            bool underRequest = false;
        };
        auto const cases = {
            Case{
                .label = "not an object",
                .entry = 7,
                .code = -32601,
                .message = "Method not found",
                .underRequest = true,
            },
            Case{
                .label = "api_version not served",
                .entry = unservedVersion,
                .code = -32606,
                .message = "invalid_API_version",
                .underRequest = true,
            },
            Case{
                .label = "admin command with no admin role",
                .entry = withMethod("stop"),
                .code = -32605,
                .message = "Forbidden",
            },
            Case{
                .label = "no method",
                .entry = json::Value(json::ValueType::Object),
                .code = -32601,
                .message = "Null method",
            },
            Case{
                .label = "null method",
                .entry = withMethod(json::ValueType::Null),
                .code = -32601,
                .message = "Null method",
            },
            Case{
                .label = "method is a number",
                .entry = withMethod(1),
                .code = -32601,
                .message = "method is not string",
            },
            Case{
                .label = "empty method",
                .entry = withMethod(""),
                .code = -32601,
                .message = "method is empty",
            },
            Case{
                .label = "ripplerpc is a number",
                .entry = numericRipplerpc,
                .code = -32601,
                .message = "ripplerpc is not a string",
            },
            Case{
                .label = "ripplerpc is not supported",
                .entry = unsupportedRipplerpc,
                .code = -32602,
                .message = "ripplerpc is not a supported version",
            },
        };

        // Posts one entry in a batch and checks the error and the copy of the entry in the answer.
        // The copy is under `request`, or it is the answer without its `error`. A secret of the
        // entry is masked in the copy.
        auto const expectRejected = [&](Case const& row) {
            auto const posted = post(env, makeBatch({row.entry}));
            auto const& answer = expectEntries(*this, posted, 1, row.label)[0u];
            expectLegacyEntryError(*this, answer, row.code, row.message, row.label);

            auto copy = row.underRequest ? memberOf(answer, jss::request) : answer;
            if (!row.underRequest && copy.isObject())
                copy.removeMember(jss::error);

            auto sent = row.entry;
            if (sent.isObject() && sent.isMember(jss::secret))
                sent[jss::secret] = std::string{rpc::kSecretMask};
            BEAST_EXPECTS(to_string(copy) == to_string(sent), std::string{row.label});
        };

        for (auto const& row : cases)
            expectRejected(row);

        // An endpoint at the drop threshold gets the overload error for each entry.
        auto const usage = overloadEndpoint(env);
        expectRejected(
            Case{
                .label = "overloaded",
                .entry = withMethod("ping"),
                .code = -32604,
                .message = "Server is overloaded",
            });
    }

    void
    testLoneRejections()
    {
        testcase("A rejected lone request has the HTTP status and the reason of its rejection");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};

        json::Value unservedVersion(json::ValueType::Object);
        unservedVersion[jss::api_version] = 99;

        struct Case
        {
            std::string_view label;
            json::Value request;
            boost::beast::http::status status;
            std::string_view body;
        };
        for (auto const& [label, request, status, body] : {
                 Case{
                     .label = "admin command with no admin role",
                     .request = makeRequest("stop"),
                     .status = boost::beast::http::status::forbidden,
                     .body = "Forbidden\r\n",
                 },
                 Case{
                     .label = "api_version not served",
                     .request = makeRequest("ping", unservedVersion),
                     .status = kBadRequest,
                     .body = "invalid_API_version\r\n",
                 },
                 Case{
                     .label = "empty method",
                     .request = makeRequest(""),
                     .status = kBadRequest,
                     .body = "method is empty\r\n",
                 },
             })
        {
            auto const reply = post(env, request);
            BEAST_EXPECTS(reply.status == status, std::string{label});
            BEAST_EXPECTS(reply.body == body, std::string{label});
        }
    }

    void
    testANulInAStringIsRefused()
    {
        testcase("A NUL character in a JSON string is refused");

        using namespace jtx;
        Env env{*this};
        RawWebSocket ws{env};

        struct Case
        {
            std::string_view label;
            std::string nul;
        };
        for (auto const& [label, nul] : {
                 Case{.label = "escaped", .nul = R"(\u0000)"},
                 Case{.label = "raw", .nul = std::string(1, '\0')},
             })
        {
            auto const posted = postText(
                env, std::format(R"({{"method":"ping","params":[{{"id":"a{}junk"}}]}})", nul));
            BEAST_EXPECTS(posted.status == kBadRequest, std::string{label});
            BEAST_EXPECTS(posted.body.starts_with("Unable to parse request: "), std::string{label});
            BEAST_EXPECTS(!posted.body.contains("junk"), std::string{label});

            auto const reply =
                exchangeWS(*this, ws, std::format(R"({{"command":"ping","id":"a{}junk"}})", nul));
            BEAST_EXPECTS(memberOf(reply, jss::error) == "jsonInvalid", std::string{label});
            BEAST_EXPECTS(!to_string(reply).contains("junk"), std::string{label});
        }
    }

    void
    testBatchIdentity()
    {
        testcase("Each batch entry reads the headers of the connection by its own role");

        using namespace jtx;

        std::string logs;
        {
            // The port has admin credentials, and the local address is a secure gateway.
            auto env = capturingEnv(
                *this, logs, beast::Severity::Debug, envconfig([](std::unique_ptr<Config> cfg) {
                    cfg = withAdminCredentials(std::move(cfg));
                    (*cfg)[Sections::kPortRpc].set(Keys::kSecureGateway, getEnvLocalhostAddr());
                    return cfg;
                }));

            boost::beast::http::fields fields;
            fields.insert("X-User", kUser);
            fields.insert("X-Forwarded-For", kForwardedFor);

            auto const expectIdentified = [this](
                                              json::Value const& result, std::string const& label) {
                BEAST_EXPECTS(memberOf(result, jss::role) == "identified", label);
                BEAST_EXPECTS(memberOf(result, jss::username) == kUser, label);
                BEAST_EXPECTS(memberOf(result, jss::ip) == kForwardedFor, label);
            };

            // The first entry is served as ADMIN and gets no header values. Each other entry is
            // IDENTIFIED and gets the X-User and the forwarded-for address of the connection.
            json::Value credentials(json::ValueType::Object);
            credentials[jss::admin_user] = kConfiguredUser;
            credentials[jss::admin_password] = kConfiguredPassword;
            json::Value ping(json::ValueType::Object);
            ping[jss::method] = "ping";

            auto const posted =
                post(env, makeBatch({makeRequest("ping", credentials), ping, ping}), fields);
            auto const& reply = expectEntries(*this, posted, 3);

            BEAST_EXPECT(memberOf(memberOf(reply[0u], jss::result), jss::role) == "admin");
            for (auto const i : {1u, 2u})
                expectIdentified(memberOf(reply[i], jss::result), std::format("entry {}", i));

            // The same entry sent alone reports the same.
            auto const alone = post(env, makeRequest("ping"), fields);
            expectIdentified(memberOf(alone.json, jss::result), "alone");
        }

        // A command that gets the header values is logged with the user. The admin entry is not.
        BEAST_EXPECT(occurrences(logs, std::format("start command: ping, user: {}", kUser)) == 3);
    }

    /**
     * @param reply The reply to a `ping`, or one entry of a batch reply.
     * @return True if `ping` reports the admin role.
     */
    [[nodiscard]] static bool
    isAdmin(json::Value const& reply)
    {
        return memberOf(memberOf(reply, jss::result), jss::role) == "admin";
    }

    /**
     * @param reply The reply to a `ping`, or one entry of a batch reply.
     * @return True if `ping` is served and reports no role.
     */
    [[nodiscard]] static bool
    hasNoRole(json::Value const& reply)
    {
        auto const& result = memberOf(reply, jss::result);
        return memberOf(result, jss::status) == jss::success && !result.isMember(jss::role);
    }

    /**
     * @param reply The reply to a `ledger_accept`, or one entry of a batch
     *        reply.
     * @return True if the command ran.
     */
    [[nodiscard]] static bool
    accepted(json::Value const& reply)
    {
        return memberOf(reply, jss::result).isMember(jss::ledger_current_index);
    }

    void
    testParamsByName()
    {
        testcase("A lone request can send its parameters as an object");

        using namespace jtx;
        Env env{*this};

        json::Value account(json::ValueType::Object);
        account[jss::account] = env.master.human();

        json::Value byName;
        byName[jss::method] = "account_info";
        byName[jss::params] = account;

        // The object form and the array form give the same result.
        for (auto const& request : {byName, makeRequest("account_info", account)})
        {
            auto const reply = post(env, request);
            BEAST_EXPECTS(reply.status == kOk, reply.body);
            BEAST_EXPECTS(
                memberOf(
                    memberOf(memberOf(reply.json, jss::result), jss::account_data), jss::Account) ==
                    env.master.human(),
                reply.body);
        }

        // `tx_history` is a command of version 1 only, so the reply shows that the version is read
        // from the object.
        for (auto const version : {1u, 2u})
        {
            json::Value request;
            request[jss::method] = "tx_history";
            request[jss::params][jss::start] = 0;
            request[jss::params][jss::api_version] = version;
            auto const reply = post(env, request);
            BEAST_EXPECTS(
                (memberOf(memberOf(reply.json, jss::result), jss::error) == "unknownCmd") ==
                    (version == 2u),
                reply.body);
        }

        // A value that is empty is an empty parameter object.
        for (auto const& empty :
             {json::Value{}, json::Value{""}, json::Value{json::ValueType::Array}})
        {
            json::Value request;
            request[jss::method] = "ping";
            request[jss::params] = empty;
            auto const reply = post(env, request);
            BEAST_EXPECTS(reply.status == kOk, to_string(empty));
        }

        // Each other form is refused.
        json::Value twoObjects(json::ValueType::Array);
        twoObjects.append(json::ValueType::Object);
        twoObjects.append(json::ValueType::Object);
        json::Value oneNumber(json::ValueType::Array);
        oneNumber.append(1);
        for (auto const& params : {json::Value{7}, oneNumber, twoObjects})
        {
            json::Value request;
            request[jss::method] = "ping";
            request[jss::params] = params;
            auto const reply = post(env, request);
            BEAST_EXPECTS(reply.status == kBadRequest, to_string(params));
            BEAST_EXPECTS(reply.body == "params unparsable\r\n", to_string(params));
        }
    }

    void
    testABatchEntryIsItsOwnParameterObject()
    {
        testcase("The handler of a method:batch entry reads the members of the entry");

        using namespace jtx;
        Env env{*this};

        json::Value account(json::ValueType::Object);
        account[jss::account] = env.master.human();

        // The handler does not read an object in `params`.
        json::Value byName;
        byName[jss::method] = "account_info";
        byName[jss::params] = account;

        // The handler reads the account of the entry, not the account in `params`.
        json::Value both = account;
        both[jss::method] = "account_info";
        both[jss::params][jss::account] = "bogus";

        // `params` of each form is accepted, because the handler does not read it.
        json::Value number;
        number[jss::method] = "ping";
        number[jss::params] = 7;

        auto const posted = post(env, makeBatch({byName, both, number}));
        auto const& reply = expectEntries(*this, posted, 3);
        BEAST_EXPECTS(
            memberOf(memberOf(reply[0u], jss::result), jss::error) == "invalidParams", posted.body);
        BEAST_EXPECTS(
            memberOf(memberOf(memberOf(reply[1u], jss::result), jss::account_data), jss::Account) ==
                env.master.human(),
            posted.body);
        BEAST_EXPECTS(
            memberOf(memberOf(reply[2u], jss::result), jss::status) == jss::success, posted.body);
    }

    void
    testBatchEntryCredentials()
    {
        testcase("A method:batch entry with no params presents its admin login in the entry");

        using namespace jtx;
        Env env{*this, withAdminCredentials(envconfig())};

        auto const login = [](std::string_view password) {
            json::Value object(json::ValueType::Object);
            object[jss::admin_user] = kConfiguredUser;
            object[jss::admin_password] = std::string{password};
            return object;
        };
        auto const flat = [&login](std::string_view method, std::string_view password) {
            auto entry = login(password);
            entry[jss::method] = std::string{method};
            return entry;
        };
        static constexpr auto kWrongPassword = "not-the-password";

        // The login is beside a `params` member, so it is not read.
        auto besideParams = flat("ping", kConfiguredPassword);
        besideParams[jss::params].append(json::ValueType::Object);

        struct Case
        {
            std::string_view label;
            json::Value entry;
            bool (*expect)(json::Value const&);
        };
        std::vector<Case> const cases{
            {
                .label = "ping, login in the entry",
                .entry = flat("ping", kConfiguredPassword),
                .expect = isAdmin,
            },
            {
                .label = "ping, wrong password in the entry",
                .entry = flat("ping", kWrongPassword),
                .expect = hasNoRole,
            },
            {
                .label = "ledger_accept, login in the entry",
                .entry = flat("ledger_accept", kConfiguredPassword),
                .expect = accepted,
            },
            {
                .label = "ping, login in params",
                .entry = makeRequest("ping", login(kConfiguredPassword)),
                .expect = isAdmin,
            },
            {
                .label = "ping, wrong password in params",
                .entry = makeRequest("ping", login(kWrongPassword)),
                .expect = hasNoRole,
            },
            {
                .label = "ping, login beside params",
                .entry = besideParams,
                .expect = hasNoRole,
            },
        };

        std::vector<json::Value> entries;
        entries.reserve(cases.size() + 1);
        for (auto const& row : cases)
            entries.push_back(row.entry);
        // The last entry is an admin command with a wrong password.
        entries.push_back(flat("ledger_accept", kWrongPassword));

        auto const posted = post(env, makeBatch(entries));
        auto const& reply = expectEntries(*this, posted, entries.size());
        for (auto i = 0u; i < cases.size(); ++i)
        {
            BEAST_EXPECTS(
                cases[i].expect(reply[i]),
                std::format("{}: {}", cases[i].label, to_string(reply[i])));
        }
        auto const& refused = reply[static_cast<unsigned>(cases.size())];
        expectLegacyEntryError(
            *this, refused, -32605, "Forbidden", "ledger_accept, wrong password");
        BEAST_EXPECT(memberOf(refused, jss::admin_password) == std::string{rpc::kSecretMask});
        BEAST_EXPECT(!posted.body.contains(kConfiguredPassword));
        BEAST_EXPECT(!posted.body.contains(kWrongPassword));

        // A lone request presents its login in `params`, in the two forms. A login at the top
        // level of a lone request is not read.
        json::Value byName;
        byName[jss::method] = "ping";
        byName[jss::params] = login(kConfiguredPassword);
        BEAST_EXPECT(isAdmin(post(env, byName).json));
        BEAST_EXPECT(isAdmin(post(env, makeRequest("ping", login(kConfiguredPassword))).json));
        BEAST_EXPECT(hasNoRole(post(env, flat("ping", kConfiguredPassword)).json));
        auto const forbidden = post(env, flat("ledger_accept", kConfiguredPassword));
        BEAST_EXPECT(forbidden.status == boost::beast::http::status::forbidden);
    }

    void
    testBatchEntryIsSignedAtItsVersion()
    {
        testcase("A method:batch entry is signed at the API version that it is served at");

        using namespace jtx;

        // A server with no peer has no current ledger. The sign commands report `noCurrent` at
        // version 1 and `notSynced` at version 2.
        TempDir const databases;
        Env env{*this, networkedWithNoPeers(envconfig(), databases)};
        if (!BEAST_EXPECT(!env.app().config().standalone()))
            return;

        auto const versionInParams = [](unsigned apiVersion) {
            json::Value params(json::ValueType::Array);
            params.append(json::ValueType::Object);
            params[0u][jss::api_version] = apiVersion;
            return params;
        };
        auto const flat = [&env](std::string_view method) {
            json::Value entry(json::ValueType::Object);
            entry[jss::method] = std::string{method};
            entry[jss::secret] = kPassphrase;
            entry[jss::tx_json][jss::TransactionType] = "AccountSet";
            entry[jss::tx_json][jss::Account] = env.master.human();
            return entry;
        };

        auto atTopLevel = flat("sign");
        atTopLevel[jss::api_version] = 2;

        auto inParams = flat("sign");
        inParams[jss::params] = versionInParams(2);

        // The version in `params` is the version of the entry.
        auto inBoth = flat("sign");
        inBoth[jss::api_version] = 1;
        inBoth[jss::params] = versionInParams(2);

        // Version 1 in `params` is the default, so the version at the top level is read.
        auto defaultInParams = flat("sign");
        defaultInParams[jss::api_version] = 2;
        defaultInParams[jss::params] = versionInParams(1);

        struct Case
        {
            std::string_view label;
            json::Value entry;
            std::string_view error;
        };
        std::vector<Case> const cases{
            {.label = "no version", .entry = flat("sign"), .error = "noCurrent"},
            {.label = "version 2 at the top level", .entry = atTopLevel, .error = "notSynced"},
            {.label = "version 2 in params", .entry = inParams, .error = "notSynced"},
            {
                .label = "version 2 in params, version 1 at the top level",
                .entry = inBoth,
                .error = "notSynced",
            },
            {
                .label = "version 1 in params, version 2 at the top level",
                .entry = defaultInParams,
                .error = "notSynced",
            },
        };

        std::vector<json::Value> entries;
        entries.reserve(cases.size());
        for (auto const& row : cases)
            entries.push_back(row.entry);

        auto const posted = post(env, makeBatch(entries));
        auto const& reply = expectEntries(*this, posted, cases.size());
        for (auto i = 0u; i < cases.size(); ++i)
        {
            BEAST_EXPECTS(
                memberOf(memberOf(reply[i], jss::result), jss::error) ==
                    std::string{cases[i].error},
                std::format("{}: {}", cases[i].label, to_string(reply[i])));
        }
        BEAST_EXPECT(!posted.body.contains(kPassphrase));
    }

    void
    testAnUnreadBodyNamesItsReason()
    {
        testcase("A body that the server does not read is answered with its reason");

        using namespace jtx;
        Env env{*this};

        for (auto const& row : unreadBodies())
            expectUnread(postText(env, row.body), row);
    }

    /**
     * @return The text of the log line of a charge for a malformed request.
     */
    [[nodiscard]] static std::string
    malformedCharge()
    {
        return std::format(" for {}", resource::kFeeMalformedRpc.toString());
    }

    void
    testUnreadBodiesAreCharged()
    {
        testcase("A body that the server cannot read pays the malformed-request fee");

        using namespace jtx;
        auto const rows = unreadBodies();

        for (auto const privileged : {false, true})
        {
            std::string logs;
            {
                auto env = capturingEnv(
                    *this,
                    logs,
                    beast::Severity::Debug,
                    privileged ? envconfig() : envconfig(noAdmin));

                for (auto const& row : rows)
                    expectUnread(postText(env, row.body), row);

                // The reply and the charge are the same at the drop threshold.
                auto const usage = overloadEndpoint(env);
                for (auto const& row : rows)
                    expectUnread(postText(env, row.body), row);
            }

            // An admin pays nothing.
            BEAST_EXPECTS(
                occurrences(logs, malformedCharge()) == (privileged ? 0 : 2 * rows.size()),
                privileged ? "admin" : "no admin");
        }
    }

    void
    testWSUnparsableFrames()
    {
        testcase("A WebSocket frame that the server cannot read pays the malformed-request fee");

        using namespace jtx;

        // The last frame is a valid request above the size limit.
        std::vector<std::string> const frames{
            "NOT JSON",
            "[1]",
            "7",
            std::format(
                R"({{"command":"ping","pad":"{}"}})",
                std::string(rpc::tuning::kMaxRequestSize, 'a')),
        };

        for (auto const privileged : {false, true})
        {
            std::string logs;
            {
                auto env = capturingEnv(
                    *this,
                    logs,
                    beast::Severity::Debug,
                    privileged ? envconfig() : envconfig(noAdmin));
                RawWebSocket ws{env};

                for (auto const& frame : frames)
                {
                    auto const reply = exchangeWS(*this, ws, frame);
                    BEAST_EXPECTS(
                        memberOf(reply, jss::error) == "jsonInvalid", frame.substr(0, 40));
                }

                // At the drop threshold the server closes the connection of a client with no
                // privilege and sends no reply. The read ends because of the close.
                auto const usage = overloadEndpoint(env);
                if (privileged)
                {
                    BEAST_EXPECT(
                        memberOf(exchangeWS(*this, ws, frames[0]), jss::error) == "jsonInvalid");
                }
                else
                {
                    BEAST_EXPECT(!ws.exchange(frames[0]));
                    BEAST_EXPECT(ws.closed());
                }
            }

            BEAST_EXPECTS(
                occurrences(logs, malformedCharge()) == (privileged ? 0 : frames.size() + 1),
                privileged ? "admin" : "no admin");
        }
    }

    void
    testWSSpecRejectionsAreCharged()
    {
        testcase("A WebSocket request that API version 3 rejects pays the malformed-request fee");

        using namespace jtx;

        auto const frame = [](std::optional<std::string_view> command, json::Value id) {
            json::Value request;
            if (command)
                request[jss::command] = std::string{*command};
            request[jss::api_version] = rpc::kApiMinimumSpecVersion.value;
            request[jss::id] = std::move(id);
            return request;
        };
        struct Case
        {
            std::string_view label;
            json::Value frame;
            json::Int code;
            std::string_view reason;
        };
        std::vector<Case> const cases{
            {
                .label = "an id that is an object",
                .frame = frame("ping", json::ValueType::Object),
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "id is not a string, a number or null",
            },
            {
                .label = "no method",
                .frame = frame(std::nullopt, 1),
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "Missing method",
            },
            {
                .label = "a refused role",
                .frame = frame("ledger_accept", 1),
                .code = rpc::kJsonRpcForbidden,
                .reason = "Forbidden",
            },
        };

        std::string logs;
        {
            // The port gives no admin role, because a privileged connection is not charged.
            auto env = capturingEnv(*this, logs, beast::Severity::Debug, envconfig(noAdmin));
            for (auto const& c : cases)
            {
                auto const reply = exchangeWSAsRpc(*this, env, c.frame);
                expectSpecError(*this, reply, c.code, c.reason, c.label);
            }
        }
        BEAST_EXPECT(occurrences(logs, malformedCharge()) == cases.size());
    }

    void
    testBatchOverload()
    {
        testcase("Each entry of a batch from a sender at the drop threshold is refused");

        using namespace jtx;

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Debug, envconfig(noAdmin));
            auto const usage = overloadEndpoint(env);

            json::Value ping(json::ValueType::Object);
            ping[jss::method] = "ping";

            // The reply has one entry for each entry of the request.
            auto const postCopies = [&](std::size_t count) {
                auto const posted = post(env, makeBatch(std::vector<json::Value>(count, ping)));
                auto const& reply = expectEntries(*this, posted, count);
                for (auto const& entry : reply)
                    expectLegacyEntryError(*this, entry, -32604, "Server is overloaded");
            };
            postCopies(1);
            postCopies(5);

            // An entry that is rejected before its role is read has its own reason.
            auto const posted = post(env, makeBatch({7, ping, 7, ping}));
            auto const& reply = expectEntries(*this, posted, 4);
            for (auto const i : {0u, 2u})
                expectLegacyEntryError(*this, reply[i], -32601, "Method not found");
            for (auto const i : {1u, 3u})
                expectLegacyEntryError(*this, reply[i], -32604, "Server is overloaded");
        }

        // An overloaded entry pays the drop fee only. The two entries that are not objects pay
        // the fee of a malformed request.
        BEAST_EXPECT(occurrences(logs, malformedCharge()) == 2);
    }

    void
    testABatchAtTheDropThresholdGetsOneDropVerdict()
    {
        testcase("A batch from a sender at the drop threshold gets one drop verdict");

        using namespace jtx;

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Warning, envconfig(noAdmin));
            auto const usage = overloadEndpoint(env);

            std::vector<json::Value> const entries(
                rpc::tuning::kMaxBatchEntries, json::Value{json::ValueType::Object});
            auto const posted = post(env, makeBatch(entries));
            auto const& reply = expectEntries(*this, posted, entries.size());
            for (auto const& entry : reply)
                expectLegacyEntryError(*this, entry, -32604, "Server is overloaded");
        }

        // The body has two warn lines: the drop verdict and its drop fee.
        auto const verdicts = occurrences(logs, " dropped with balance ");
        auto const fees = occurrences(logs, std::format(" for {}", resource::kFeeDrop.toString()));
        BEAST_EXPECTS(verdicts == 1, std::format("{} drop verdicts", verdicts));
        BEAST_EXPECTS(fees == 1, std::format("{} drop fees", fees));
    }

    void
    testAnArrayWithNoObjectAnswersEachEntry()
    {
        testcase("An array with no JSON object gets one error object for each entry");

        using namespace jtx;
        static constexpr std::string_view kNoObject = R"([1,"a",[2]])";
        static constexpr std::size_t kEntries = 3;

        std::string logs;
        {
            // The port gives no admin role, because a privileged connection is not charged.
            auto env = capturingEnv(*this, logs, beast::Severity::Debug, envconfig(noAdmin));

            // The reply has one entry for each entry of the request.
            auto const expectEachEntryRefused = [&](std::string_view sender) {
                auto const posted = postText(env, std::string{kNoObject});
                auto const label = std::format("{}: {}", sender, posted.body);
                BEAST_EXPECTS(posted.status == kBadRequest, label);
                if (!BEAST_EXPECTS(posted.json.isArray() && posted.json.size() == kEntries, label))
                    return;
                for (auto const& entry : posted.json)
                {
                    expectSpecError(
                        *this,
                        entry,
                        rpc::kJsonRpcInvalidRequest,
                        "Request is not a JSON object",
                        label);
                    BEAST_EXPECTS(memberOf(entry, jss::id).isNull(), label);
                }
            };
            expectEachEntryRefused("a sender below the drop threshold");

            // A sender at the drop threshold gets the same reply.
            auto const usage = overloadEndpoint(env);
            expectEachEntryRefused("a sender at the drop threshold");
        }

        // Each entry of the two bodies pays the fee of a malformed request.
        BEAST_EXPECT(occurrences(logs, malformedCharge()) == 2 * kEntries);
    }

    void
    testBatchEntryLimit()
    {
        testcase("A method:batch body has at most 100 entries at each API version");

        using namespace jtx;
        Env env{*this};

        for (auto const version : {1u, 2u})
        {
            json::Value ping(json::ValueType::Object);
            ping[jss::method] = "ping";
            ping[jss::api_version] = version;

            auto const served = post(env, makeBatch(std::vector<json::Value>(100, ping)));
            auto const& reply =
                expectEntries(*this, served, 100, std::format("version {}", version));
            for (auto const& entry : reply)
            {
                BEAST_EXPECT(memberOf(memberOf(entry, jss::result), jss::status) == jss::success);
            }

            auto const refused = post(env, makeBatch(std::vector<json::Value>(101, ping)));
            BEAST_EXPECT(refused.status == kBadRequest);
            BEAST_EXPECT(refused.body == "Batch has too many entries\r\n");
        }
    }

    void
    testAClientBehindAGatewayPaysForItsBody()
    {
        testcase("A body from a secure gateway is charged to the forwarded-for address");

        using namespace jtx;

        // A request with X-User is identified and pays nothing. A request with only the
        // forwarded-for address has the role PROXY, and that address pays.
        for (auto const identified : {false, true})
        {
            std::string logs;
            {
                auto env =
                    capturingEnv(*this, logs, beast::Severity::Debug, envconfig(secureGateway));

                boost::beast::http::fields fields;
                fields.insert("X-Forwarded-For", kForwardedFor);
                if (identified)
                    fields.insert("X-User", kUser);

                auto const reply = postText(env, "{", fields);
                BEAST_EXPECT(reply.status == kBadRequest);
            }

            auto const charge = std::format("{}{}", kForwardedFor, malformedCharge());
            BEAST_EXPECTS(occurrences(logs, malformedCharge()) == (identified ? 0u : 1u), logs);
            BEAST_EXPECTS(identified || logs.contains(charge), logs);
        }
    }

    void
    testNonStringCommandNameIsUnknown()
    {
        testcase("A command name that is not a string is an unknown command");

        using namespace jtx;

        std::string logs;
        {
            auto env = capturingEnv(*this, logs, beast::Severity::Error);

            struct Case
            {
                std::string_view label;
                json::Value method;
            };
            for (auto const& [label, method] : {
                     Case{.label = "object", .method = json::ValueType::Object},
                     Case{.label = "array", .method = json::ValueType::Array},
                     Case{.label = "integer", .method = 5},
                     Case{.label = "real", .method = 1.5},
                     Case{.label = "null", .method = json::ValueType::Null},
                     Case{.label = "boolean", .method = true},
                 })
            {
                json::Value params(json::ValueType::Object);
                params[jss::method] = method;
                params[jss::secret] = kSensitiveSeed;

                auto const reply = post(env, makeRequest("ping", params));
                BEAST_EXPECTS(reply.status == kOk, std::string{label});

                auto const& result = memberOf(reply.json, jss::result);
                BEAST_EXPECTS(memberOf(result, jss::error) == "unknownCmd", reply.body);
                BEAST_EXPECTS(
                    memberOf(result, jss::error_code) == RpcUnknownCommand, std::string{label});

                // The copy of the request has the member as the client sent it, and the secret
                // masked.
                auto const& request = memberOf(result, jss::request);
                BEAST_EXPECTS(memberOf(request, jss::command) == "ping", std::string{label});
                BEAST_EXPECTS(memberOf(request, jss::method) == method, std::string{label});
                BEAST_EXPECTS(
                    memberOf(request, jss::secret) == std::string{rpc::kSecretMask},
                    std::string{label});
            }

            // A string that is equal to `command` names the command.
            json::Value params(json::ValueType::Object);
            params[jss::method] = "ping";
            auto const served = post(env, makeRequest("ping", params));
            BEAST_EXPECTS(
                memberOf(memberOf(served.json, jss::result), jss::status) == jss::success,
                served.body);

            // A string that is not equal to `command` names no command.
            params[jss::method] = "server_info";
            auto const refused = post(env, makeRequest("ping", params));
            BEAST_EXPECTS(
                memberOf(memberOf(refused.json, jss::result), jss::error) == "unknownCmd",
                refused.body);
        }

        // The reply is the error of the handler lookup, and the log has no error line.
        BEAST_EXPECTS(!logs.contains("Internal error"), logs);
    }

    void
    testStartupCommandWithNoUsableNameIsRefused()
    {
        testcase(
            "A startup command with no command name, or with a name that is not a string, is "
            "refused");

        using namespace jtx;

        std::string logs;
        {
            auto const env = capturingEnv(
                *this, logs, beast::Severity::Fatal, envconfig([](std::unique_ptr<Config> cfg) {
                    // The test config is quiet, and a quiet server does not write the result.
                    cfg->setupControl(false, false, true);
                    // The text after the array keeps the line from the form of a section name.
                    cfg->loadFromString(
                        std::format(
                            "[{}]\n"
                            R"({{"command": {{}}}})"
                            "\n"
                            R"({{"method": []}})"
                            "\n"
                            R"({{"command": null}})"
                            "\n"
                            R"({{"passphrase": "x"}})"
                            "\n"
                            "[1] // An array.\n",
                            Sections::kRpcStartup));
                    return cfg;
                }));
        }

        // Each of the five commands ran and was refused with the error of the handler lookup.
        BEAST_EXPECTS(occurrences(logs, "Startup RPC: ") == 5, logs);
        BEAST_EXPECTS(occurrences(logs, R"("error":"unknownCmd")") == 3, logs);
        BEAST_EXPECTS(occurrences(logs, R"("error":"commandMissing")") == 2, logs);
    }

public:
    void
    run() override
    {
        testRipplerpcVersions();
        testPrivilegedRequestIsNotShed();
        testLegacyBatchEntryRejections();
        testLoneRejections();
        testANulInAStringIsRefused();
        testBatchIdentity();
        testParamsByName();
        testABatchEntryIsItsOwnParameterObject();
        testBatchEntryCredentials();
        testBatchEntryIsSignedAtItsVersion();
        testAnUnreadBodyNamesItsReason();
        testUnreadBodiesAreCharged();
        testWSUnparsableFrames();
        testWSSpecRejectionsAreCharged();
        testBatchOverload();
        testABatchAtTheDropThresholdGetsOneDropVerdict();
        testAnArrayWithNoObjectAnswersEachEntry();
        testBatchEntryLimit();
        testAClientBehindAGatewayPaysForItsBody();
        testNonStringCommandNameIsUnknown();
        testStartupCommandWithNoUsableNameIsRefused();
    }
};

BEAST_DEFINE_TESTSUITE(RequestScreening, rpc, xrpl);

}  // namespace xrpl::test
