#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/RpcRequests.h>
#include <test/jtx/ThrowingLogs.h>
#include <test/jtx/envconfig.h>

#include <xrpl/basics/Mutex.hpp>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/detail/Tuning.h>

#include <boost/beast/http/status.hpp>

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

class ApiVersion3_test : public beast::unit_test::Suite
{
    // What a reply to `tx_history` shows. The command runs at API version 1 and is unknown at
    // versions 2 and 3.
    static constexpr std::string_view kRan = "ran at version 1";
    static constexpr std::string_view kUnknown = "unknownCmd";
    static constexpr std::string_view kInvalid = "invalid_API_version";
    static constexpr std::string_view kUnparsable = "params unparsable";
    static constexpr std::string_view kInParams = "Request names api_version in params";
    static constexpr std::string_view kInParamsObject = "error object with kInParams";

    /**
     * Builds a `tx_history` request that can name a version in two places.
     *
     * @param topLevel The `api_version` beside the method, or null for none.
     * @param inParams The `api_version` in the parameters, or null for none.
     * @return The request, with its parameters in a one-element array.
     */
    static json::Value
    txHistoryNaming(json::Value const& topLevel, json::Value const& inParams = {})
    {
        json::Value params(json::ValueType::Object);
        params[jss::start] = 0u;
        if (!inParams.isNull())
            params[jss::api_version] = inParams;

        json::Value request = makeRequest("tx_history", std::move(params));
        if (!topLevel.isNull())
            request[jss::api_version] = topLevel;
        return request;
    }

    /**
     * Builds a `tx_history` request with no `params` member.
     *
     * @param apiVersion The `api_version` beside the method, or null for none.
     * @return The request.
     */
    static json::Value
    flatTxHistory(json::Value const& apiVersion)
    {
        json::Value entry;
        entry[jss::method] = "tx_history";
        entry[jss::start] = 0u;
        if (!apiVersion.isNull())
            entry[jss::api_version] = apiVersion;
        return entry;
    }

    /**
     * Names what the reply to one `tx_history` request shows.
     *
     * @param reply The reply object of a lone request, or one element of the
     *        reply of a batch.
     * @return kRan, kUnknown, kInvalid, kUnparsable, or the reply as text.
     */
    static std::string
    txHistoryOutcome(json::Value const& reply)
    {
        auto const result = rpcPayload(reply);
        // The handler of a batch entry below version 3 does not read `params`, so it runs and
        // finds no `start`.
        if ((memberOf(result, jss::status) == "success" && result.isMember(jss::txs)) ||
            memberOf(result, jss::error) == "invalidParams")
            return std::string{kRan};
        if (memberOf(result, jss::error) == "unknownCmd")
            return std::string{kUnknown};

        // A rejection of version 3 has the reason of `params` in `data`.
        bool const spec = isSpecEnvelope(reply);
        auto const& rejection =
            spec ? errorObject(reply) : memberOf(errorObject(reply), jss::error);
        if (memberOf(rejection, jss::code) == rpc::kJsonRpcWrongVersion &&
            memberOf(rejection, jss::message) == jss::invalid_API_version)
            return std::string{kInvalid};
        if (memberOf(rejection, jss::code) == rpc::kJsonRpcInvalidParams &&
            memberOf(rejection, spec ? jss::data : jss::message) == std::string{kUnparsable})
            return std::string{kUnparsable};
        return to_string(reply);
    }

    /**
     * Names what the HTTP reply to a lone `tx_history` request shows.
     *
     * @param reply The reply of the server.
     * @return kInvalid for the plain text of a version that is not served,
     *         kInParams for the plain text of that reason, kInParamsObject
     *         for an error object with that reason, else what
     *         txHistoryOutcome() gives for the body.
     */
    static std::string
    txHistoryOutcome(HttpReply const& reply)
    {
        if (reply.status == kBadRequest && reply.body == "invalid_API_version\r\n")
            return std::string{kInvalid};
        if (reply.status == kBadRequest && reply.body == std::format("{}\r\n", kInParams))
            return std::string{kInParams};

        auto const& error = errorObject(reply.json);
        if (reply.status == kBadRequest &&
            memberOf(error, jss::code) == rpc::kJsonRpcInvalidRequest &&
            memberOf(error, jss::data) == std::string{kInParams})
            return std::string{kInParamsObject};
        return txHistoryOutcome(reply.json);
    }

    /**
     * Builds a `method: "batch"` body that can name a version at its top
     * level.
     *
     * @param topLevel The `api_version` of the body, or null for none.
     * @param entries The entries, in order.
     * @return The body.
     */
    static json::Value
    batchNaming(json::Value const& topLevel, std::vector<json::Value> const& entries)
    {
        json::Value body = makeBatch(entries);
        if (!topLevel.isNull())
            body[jss::api_version] = topLevel;
        return body;
    }

    /**
     * The API version from which a reply follows the JSON-RPC 2.0
     * specification, as a number that a request can hold.
     */
    static constexpr unsigned kSpecVersion = rpc::kApiMinimumSpecVersion;

    /**
     * The `id` member of a reply to a request with the `id` 1.0.
     */
    static constexpr std::string_view kWholeNumberId = R"("id":1,)";

    /**
     * The `id` of the `warnings` entry that is the load notice.
     */
    static constexpr int kLoadWarningId = 2003;

    /**
     * Returns whether an entry of `warnings` is the load notice.
     *
     * @param entry One element of the `warnings` array.
     * @return True for the `id` and the `message` of the load notice.
     */
    static bool
    isLoadWarning(json::Value const& entry)
    {
        return memberOf(entry, jss::id) == kLoadWarningId &&
            memberOf(entry, jss::message) == "You are about to be rate limited";
    }

    /**
     * Returns the `id` values that the JSON-RPC 2.0 specification does not
     * allow, one of each kind, each with a label.
     *
     * @return An object, an array and a boolean.
     */
    static std::vector<std::pair<std::string_view, json::Value>> const&
    unusableIds()
    {
        static std::vector<std::pair<std::string_view, json::Value>> const kIds{
            {"object id", json::Value{json::ValueType::Object}},
            {"array id", json::Value{json::ValueType::Array}},
            {"boolean id", json::Value{true}},
        };
        return kIds;
    }

    /**
     * Makes a request name API version 3 at its top level.
     *
     * @param request The request.
     * @param id The `id` to set at the top level, or nullopt for none.
     * @return The changed request.
     */
    static json::Value
    atVersion3(json::Value request, std::optional<json::Value> const& id = std::nullopt)
    {
        request[jss::api_version] = kSpecVersion;
        if (id)
            request[jss::id] = *id;
        return request;
    }

    /**
     * Builds a WebSocket message.
     *
     * @param command The `command` of the message.
     * @param apiVersion The `api_version` of the message.
     * @return The message, to which a caller adds its arguments.
     */
    static json::Value
    wsFrame(std::string_view command, unsigned apiVersion)
    {
        json::Value frame;
        frame[jss::command] = std::string{command};
        frame[jss::api_version] = apiVersion;
        return frame;
    }

    /**
     * Builds a `ledger` request with the deprecated field `type`, for which
     * the handler reports one `warnings` entry.
     *
     * @return The request.
     */
    static json::Value
    deprecatedLedgerRequest()
    {
        json::Value params(json::ValueType::Object);
        params[jss::type] = "account";
        return makeRequest("ledger", std::move(params));
    }

    /**
     * Builds a request that names its API version where the server reads
     * that version: at the top level from rpc::kApiMinimumSpecVersion, else
     * in its parameters.
     *
     * @param method The method.
     * @param params The parameters.
     * @param apiVersion The `api_version` to name.
     * @return The request.
     */
    static json::Value
    requestAt(std::string_view method, json::Value params, unsigned apiVersion)
    {
        if (rpc::isSpecVersion(apiVersion))
            return atVersion3(makeRequest(method, std::move(params)));
        params[jss::api_version] = apiVersion;
        return makeRequest(method, std::move(params));
    }

    /**
     * Names what the reply of a handler shows, in each envelope and on each
     * transport.
     *
     * @param reply A whole reply.
     * @return `success`, or the token of the error. An error of API version 3
     *         also has its message: `<token>: <message>`.
     */
    static std::string
    outcomeOf(json::Value const& reply)
    {
        auto const text = [](json::Value const& value) {
            return value.isString() ? value.asString() : to_string(value);
        };

        if (isSpecEnvelope(reply))
        {
            if (!reply.isMember(jss::error))
                return "success";
            auto const& error = errorObject(reply);
            return std::format(
                "{}: {}",
                text(memberOf(memberOf(error, jss::data), jss::error)),
                text(memberOf(error, jss::message)));
        }

        // A WebSocket reply has `status` beside `result`. A JSON-RPC reply has it in `result`.
        auto const& body = reply.isMember(jss::status) ? reply : memberOf(reply, jss::result);
        if (memberOf(body, jss::status) == "success")
            return "success";
        return text(memberOf(body, jss::error));
    }

    void
    testTopLevelVersion()
    {
        testcase("A lone request can name API version 3 or above beside its method");

        using namespace jtx;
        Env env{*this};
        Env noBeta{*this, envconfig(noBetaApi)};

        json::Value const none;
        struct Case
        {
            json::Value topLevel;
            json::Value inParams;
            std::string_view outcome;
            bool beta = true;
        };
        for (auto const& c : {
                 Case{.topLevel = none, .inParams = 2u, .outcome = kUnknown},
                 // A top-level value that is not an integer of 3 or above is not read.
                 Case{.topLevel = 0, .inParams = none, .outcome = kRan},
                 Case{.topLevel = -1, .inParams = none, .outcome = kRan},
                 Case{.topLevel = -3, .inParams = none, .outcome = kRan},
                 Case{.topLevel = 1u, .inParams = none, .outcome = kRan},
                 Case{.topLevel = 2u, .inParams = none, .outcome = kRan},
                 Case{.topLevel = 3.5, .inParams = none, .outcome = kRan},
                 Case{.topLevel = "abc", .inParams = none, .outcome = kRan},
                 Case{.topLevel = "3", .inParams = none, .outcome = kRan},
                 // Version 3 is served, because the server has `[beta_rpc_api]`.
                 Case{.topLevel = 3u, .inParams = none, .outcome = kUnknown},
                 // An integer above each version that the server serves is refused in the two
                 // places.
                 Case{.topLevel = 99u, .inParams = none, .outcome = kInvalid},
                 Case{.topLevel = 3000000000u, .inParams = none, .outcome = kInvalid},
                 Case{.topLevel = none, .inParams = 99u, .outcome = kInvalid},
                 // A request that names a version of 3 or above at its top level is refused when
                 // its parameters have an `api_version`, with each value.
                 Case{.topLevel = 3u, .inParams = 3u, .outcome = kInParamsObject},
                 Case{.topLevel = 3u, .inParams = 2u, .outcome = kInParamsObject},
                 Case{.topLevel = 3u, .inParams = 1u, .outcome = kInParamsObject},
                 Case{.topLevel = 3u, .inParams = "3", .outcome = kInParamsObject},
                 // A top-level version that the server does not serve is refused for the version.
                 Case{.topLevel = 99u, .inParams = 1u, .outcome = kInvalid},
                 // The parameters cannot name a version of 3 or above. One that the server serves
                 // at the top level gets the reason.
                 Case{.topLevel = none, .inParams = 3u, .outcome = kInParams},
                 Case{.topLevel = 2u, .inParams = 3u, .outcome = kInParams},
                 Case{.topLevel = none, .inParams = "3", .outcome = kInvalid},
                 // A top-level value below 3 is not read, so the parameters name the version.
                 Case{.topLevel = 1u, .inParams = 2u, .outcome = kUnknown},
                 Case{.topLevel = 2u, .inParams = 1u, .outcome = kRan},
                 // With no `[beta_rpc_api]` the server does not serve version 3.
                 Case{.topLevel = 3u, .inParams = none, .outcome = kInvalid, .beta = false},
                 Case{.topLevel = none, .inParams = 3u, .outcome = kInvalid, .beta = false},
                 Case{.topLevel = 2u, .inParams = none, .outcome = kRan, .beta = false},
                 Case{.topLevel = 3u, .inParams = 1u, .outcome = kInvalid, .beta = false},
             })
        {
            auto const reply = post(c.beta ? env : noBeta, txHistoryNaming(c.topLevel, c.inParams));
            BEAST_EXPECTS(
                txHistoryOutcome(reply) == c.outcome,
                std::format(
                    "top level {}, parameters {}, beta {}: {}",
                    to_string(c.topLevel),
                    to_string(c.inParams),
                    c.beta,
                    reply.body));
        }

        // A top-level null is no version: the parameters name the version.
        {
            json::Value request = txHistoryNaming(none, 2u);
            request[jss::api_version] = json::Value{};
            auto const reply = post(env, request);
            BEAST_EXPECTS(txHistoryOutcome(reply) == kUnknown, reply.body);
        }

        // The refusal applies to an `api_version` in a `params` object, and to a null one.
        for (auto const& inParams : {json::Value{3u}, json::Value{}})
        {
            json::Value request = txHistoryNaming(3u);
            json::Value params = request[jss::params][0u];
            params[jss::api_version] = inParams;
            request[jss::params] = std::move(params);
            request[jss::id] = 7;
            auto const reply = post(env, request);
            BEAST_EXPECTS(txHistoryOutcome(reply) == kInParamsObject, reply.body);
            // The error object has the `id` of the request.
            BEAST_EXPECTS(memberOf(reply.json, jss::id) == 7, reply.body);
        }
    }

    void
    testMethodBatchIsServedBelowVersion3()
    {
        testcase("Each entry of a method:batch body is served at its own version below 3");

        using namespace jtx;
        Env env{*this};
        Env noBeta{*this, envconfig(noBetaApi)};

        json::Value const none;

        // Builds a `tx_history` entry that names a version in a `params` object, and can name
        // one at its top level.
        auto const namingInObject = [](json::Value const& topLevel, json::Value const& version) {
            json::Value entry = txHistoryNaming(topLevel, version);
            json::Value params = entry[jss::params][0u];
            entry[jss::params] = std::move(params);
            return entry;
        };

        struct Served
        {
            std::string_view label;
            json::Value body;
            std::vector<std::string_view> entries;  ///< The outcome of each entry.
            bool beta = true;
        };
        for (auto const& c : {
                 // Each entry is served at its own version, and the top level is not read.
                 Served{
                     .label = "entries at 1 and 2",
                     .body =
                         batchNaming(none, {txHistoryNaming(none, 1u), txHistoryNaming(none, 2u)}),
                     .entries = {kRan, kUnknown},
                 },
                 Served{
                     .label = "no version beside 2",
                     .body = batchNaming(
                         none, {txHistoryNaming(none), flatTxHistory(none), flatTxHistory(2u)}),
                     .entries = {kRan, kRan, kUnknown},
                 },
                 Served{
                     .label = "top-level string 2",
                     .body = batchNaming("2", {flatTxHistory(none), flatTxHistory(1u)}),
                     .entries = {kRan, kRan},
                 },
                 Served{
                     .label = "top-level integer 2",
                     .body = batchNaming(2u, {flatTxHistory(none), flatTxHistory(1u)}),
                     .entries = {kRan, kRan},
                 },
                 Served{
                     .label = "top-level string 3",
                     .body = batchNaming("3", {flatTxHistory(none)}),
                     .entries = {kRan},
                 },
                 Served{
                     .label = "entry at 99 beside 1 and 2",
                     .body = batchNaming(
                         none, {flatTxHistory(99u), flatTxHistory(1u), flatTxHistory(2u)}),
                     .entries = {kInvalid, kRan, kUnknown},
                 },
                 // Version 1 in the parameters of an entry yields to version 2 at its top level.
                 Served{
                     .label = "an entry with 1 in the parameters and 2 at its top level",
                     .body = batchNaming(none, {txHistoryNaming(2u, 1u)}),
                     .entries = {kUnknown},
                 },
                 // An entry cannot name version 3. The entry gets its own rejection, and each other
                 // entry is served.
                 Served{
                     .label = "an entry at 3 in a body that names no version",
                     .body = batchNaming(
                         none, {flatTxHistory(none), flatTxHistory(3u), txHistoryNaming(none)}),
                     .entries = {kRan, kInvalid, kRan},
                 },
                 Served{
                     .label = "entries at 2 and 3",
                     .body = batchNaming(none, {flatTxHistory(2u), flatTxHistory(3u)}),
                     .entries = {kUnknown, kInvalid},
                 },
                 Served{
                     .label = "entries at 3 and 1 in the parameters",
                     .body = batchNaming(none, {flatTxHistory(3u), txHistoryNaming(none, 1u)}),
                     .entries = {kInvalid, kRan},
                 },
                 Served{
                     .label = "top level 2 and an entry with 3 in a params array",
                     .body = batchNaming(2u, {txHistoryNaming(2u, 3u), flatTxHistory(none)}),
                     .entries = {kInvalid, kRan},
                 },
                 Served{
                     .label = "an entry with 1 in the parameters and 3 at its top level",
                     .body = batchNaming(none, {txHistoryNaming(3u, 1u)}),
                     .entries = {kInvalid},
                 },
                 // A `params` object of such an entry is not read.
                 Served{
                     .label = "an entry at 3 in a params object",
                     .body = batchNaming(none, {flatTxHistory(none), namingInObject(none, 3u)}),
                     .entries = {kRan, kRan},
                 },
                 Served{
                     .label = "an entry with 3 in a params object and 2 at its top level",
                     .body = batchNaming(none, {namingInObject(2u, 3u), flatTxHistory(none)}),
                     .entries = {kUnknown, kRan},
                 },
                 Served{
                     .label = "an entry with 2 in a params object and 3 at its top level",
                     .body = batchNaming(none, {namingInObject(3u, 2u)}),
                     .entries = {kInvalid},
                 },
                 // A `params` object that names a version below 3 is not read.
                 Served{
                     .label = "an entry at 2 in a params object",
                     .body = batchNaming(none, {namingInObject(none, 2u)}),
                     .entries = {kRan},
                 },
                 // With no `[beta_rpc_api]` an entry gets the same replies.
                 Served{
                     .label = "no beta: an entry at 3 beside 2 and none",
                     .body = batchNaming(
                         none, {flatTxHistory(3u), flatTxHistory(2u), flatTxHistory(none)}),
                     .entries = {kInvalid, kUnknown, kRan},
                     .beta = false,
                 },
                 Served{
                     .label = "no beta: an entry at 3 in a params object",
                     .body = batchNaming(none, {namingInObject(none, 3u)}),
                     .entries = {kRan},
                     .beta = false,
                 },
             })
        {
            auto const posted = post(c.beta ? env : noBeta, c.body);
            auto const label = std::format("{}: {}", c.label, posted.body);
            auto const& reply = expectEntries(*this, posted, c.entries.size(), label);
            for (auto i = 0u; i < reply.size(); ++i)
                BEAST_EXPECTS(txHistoryOutcome(reply[i]) == c.entries[i], label);
        }
    }

    void
    testBatchIsNoMethodAtVersion3()
    {
        testcase("A version 3 request with the method batch gets the answer of an unknown method");

        using namespace jtx;
        Env env{*this};
        Env noBeta{*this, envconfig(noBetaApi)};

        json::Value const none;
        json::Value noArguments(json::ValueType::Array);
        noArguments.append(json::Value{json::ValueType::Object});

        struct Case
        {
            std::string_view label;
            json::Value body;
            std::string_view outcome;  ///< What txHistoryOutcome() gives, or empty for no check.
            bool beta = true;
        };
        for (auto c : {
                 Case{
                     .label = "one parameter object with no members",
                     .body = batchNaming(3u, {json::Value{json::ValueType::Object}}),
                     .outcome = kUnknown,
                 },
                 Case{
                     .label = "one entry",
                     .body = batchNaming(3u, {flatTxHistory(none)}),
                     .outcome = "",
                 },
                 Case{
                     .label = "two entries",
                     .body = batchNaming(3u, {flatTxHistory(none), flatTxHistory(3u)}),
                     .outcome = "",
                 },
                 Case{
                     .label = "an entry that names version 2",
                     .body = batchNaming(3u, {flatTxHistory(none), flatTxHistory(2u)}),
                     .outcome = "",
                 },
                 Case{
                     .label = "no entry",
                     .body = batchNaming(3u, {}),
                     .outcome = kUnknown,
                 },
                 Case{
                     .label = "101 entries",
                     .body = batchNaming(3u, std::vector<json::Value>(101, flatTxHistory(none))),
                     .outcome = "",
                 },
                 Case{
                     .label = "version 99",
                     .body = batchNaming(99u, {flatTxHistory(none)}),
                     .outcome = kInvalid,
                 },
                 Case{
                     .label = "no beta",
                     .body = batchNaming(3u, {flatTxHistory(none)}),
                     .outcome = kInvalid,
                     .beta = false,
                 },
             })
        {
            auto& server = c.beta ? env : noBeta;
            auto const posted = post(server, c.body);
            auto const label = std::format("{}: {}", c.label, posted.body);
            if (!c.outcome.empty())
                BEAST_EXPECTS(txHistoryOutcome(posted) == c.outcome, label);

            // The same body with a method that the server does not have gets the same reply. The
            // reply can have the name of the method.
            static constexpr std::string_view kNoSuchMethod = "no_such_method";
            c.body[jss::method] = std::string{kNoSuchMethod};
            auto unknown = post(server, c.body);
            if (auto const at = unknown.body.find(kNoSuchMethod); at != std::string::npos)
                unknown.body.replace(at, kNoSuchMethod.size(), "batch");
            BEAST_EXPECTS(posted.status == unknown.status, label);
            BEAST_EXPECTS(posted.body == unknown.body, label);
        }
    }

    void
    testSpecSuccessEnvelope()
    {
        testcase("API version 3 answers a request with a JSON-RPC 2.0 response object");

        using namespace jtx;
        Env env{*this};

        // The reply has the `id` of the request with its type, or null.
        struct IdCase
        {
            std::string_view label;
            std::optional<json::Value> id;
            std::string_view text;  ///< The `id` in the body of the reply.
        };
        for (auto const& c : std::vector<IdCase>{
                 {.label = "integer", .id = json::Value{7}, .text = "7"},
                 {.label = "negative integer", .id = json::Value{-7}, .text = "-7"},
                 {
                     .label = "above the signed range",
                     .id = json::Value{3000000000u},
                     .text = "3000000000",
                 },
                 {.label = "string", .id = json::Value{"abc"}, .text = R"("abc")"},
                 {.label = "fraction", .id = json::Value{1.5}, .text = "1.5"},
                 {.label = "explicit null", .id = json::Value(), .text = "null"},
                 {.label = "no id", .id = std::nullopt, .text = "null"},
             })
        {
            auto const posted = post(env, atVersion3(makeRequest("ledger_closed"), c.id));
            auto const label = std::format("{}: {}", c.label, posted.body);
            auto const& reply = posted.json;
            auto const& result = memberOf(reply, jss::result);

            BEAST_EXPECTS(posted.status == kOk, label);
            BEAST_EXPECTS(memberOf(reply, jss::jsonrpc) == rpc::kJsonRpcVersion, label);
            BEAST_EXPECTS(posted.body.contains(std::format(R"("id":{},)", c.text)), label);
            BEAST_EXPECTS(result.isMember(jss::ledger_hash), label);
            BEAST_EXPECTS(!reply.isMember(jss::status), label);
            BEAST_EXPECTS(!result.isMember(jss::status), label);
            BEAST_EXPECTS(!reply.isMember(jss::warnings), label);
        }

        // A number with a fraction part of zero is written as the reader holds it.
        {
            auto const posted = postText(env, R"({"method":"ping","api_version":3,"id":1.0})");
            BEAST_EXPECTS(posted.status == kOk, posted.body);
            BEAST_EXPECTS(posted.body.contains(kWholeNumberId), posted.body);
        }

        // `ripplerpc` is not read, whatever its value.
        for (auto const* ripplerpc : {"1.0", "3.0", "abc"})
        {
            json::Value params(json::ValueType::Object);
            params[jss::ripplerpc] = ripplerpc;

            auto const posted = post(env, atVersion3(makeRequest("ledger_closed", params)));
            BEAST_EXPECTS(posted.status == kOk, ripplerpc);
            BEAST_EXPECTS(memberOf(posted.json, jss::jsonrpc) == rpc::kJsonRpcVersion, posted.body);
            BEAST_EXPECTS(posted.json.isMember(jss::result), posted.body);
            BEAST_EXPECTS(!posted.json.isMember(jss::ripplerpc), posted.body);
        }

        // `params` can be the object that a handler reads, in place of an array that holds it.
        {
            json::Value request;
            request[jss::method] = "ledger_closed";
            request[jss::id] = 11;
            request[jss::api_version] = kSpecVersion;
            request[jss::params] = json::Value{json::ValueType::Object};

            auto const posted = post(env, request);
            BEAST_EXPECTS(memberOf(posted.json, jss::jsonrpc) == rpc::kJsonRpcVersion, posted.body);
            BEAST_EXPECTS(memberOf(posted.json, jss::id) == 11, posted.body);
            BEAST_EXPECTS(posted.json.isMember(jss::result), posted.body);
        }

        // A request with no `params`, with `[]` or with `[null]` is served with no parameters.
        for (auto const* params : {"", R"(,"params":[])", R"(,"params":[null])"})
        {
            auto const posted = postText(
                env, std::format(R"({{"method":"ping","api_version":3,"id":1{}}})", params));
            BEAST_EXPECTS(posted.status == kOk, params);
            BEAST_EXPECTS(memberOf(posted.json, jss::result).isObject(), posted.body);
        }
    }

    void
    testSpecErrorEnvelope()
    {
        testcase("API version 3 reports a handler error as a JSON-RPC 2.0 error object");

        using namespace jtx;
        Env env{*this};

        auto const withParam = [](std::string_view method, json::StaticString name, json::Value v) {
            json::Value params(json::ValueType::Object);
            params[name] = std::move(v);
            return atVersion3(makeRequest(method, std::move(params)), json::Value{1});
        };

        // The XRPL token and code are in `data`.
        struct Case
        {
            json::Value request;
            std::string_view token;
            ErrorCodeI code;
            boost::beast::http::status status;
            std::string_view message;
            std::string_view dataMessage;  ///< `data.error_message`, or empty for no member.
        };
        using enum boost::beast::http::status;
        std::vector<Case> const cases{
            // Method not found has the fixed message, and the text of the handler in `data`.
            {
                .request = atVersion3(makeRequest("no_such_method"), json::Value{1}),
                .token = "unknownCmd",
                .code = RpcUnknownCommand,
                .status = not_found,
                .message = "Method not found",
                .dataMessage = "Unknown method.",
            },
            {
                .request = withParam("ledger", jss::ledger_index, 999999),
                .token = "lgrNotFound",
                .code = RpcLgrNotFound,
                .status = not_found,
                .message = "ledgerNotFound",
                .dataMessage = {},
            },
            {
                .request = withParam("account_info", jss::account, "bogus"),
                .token = "actMalformed",
                .code = RpcActMalformed,
                .status = bad_request,
                .message = "Account malformed.",
                .dataMessage = {},
            },
            {
                .request = withParam("account_info", jss::account, Account{"absent"}.human()),
                .token = "actNotFound",
                .code = RpcActNotFound,
                .status = not_found,
                .message = "Account not found.",
                .dataMessage = {},
            },
            // `submit` reports the detail of a failure in `error_exception`. The detail is the
            // `message`, and the `error_message` of the command stays in `data`.
            {
                .request = withParam("submit", jss::tx_blob, "DEADBEEF"),
                .token = "invalidTransaction",
                .code = RpcInvalidTransaction,
                .status = bad_request,
                .message = "Transaction length invalid",
                .dataMessage = "Transaction is invalid.",
            },
        };
        for (auto const& c : cases)
        {
            auto const posted = post(env, c.request);
            auto const label = std::format("{}: {}", c.token, posted.body);
            auto const& reply = posted.json;
            auto const& error = errorObject(reply);
            auto const& data = memberOf(error, jss::data);
            bool const unknown = c.code == RpcUnknownCommand;

            BEAST_EXPECTS(posted.status == c.status, label);
            BEAST_EXPECTS(memberOf(reply, jss::jsonrpc) == rpc::kJsonRpcVersion, label);
            BEAST_EXPECTS(memberOf(reply, jss::id) == 1, label);
            BEAST_EXPECTS(!reply.isMember(jss::result), label);
            BEAST_EXPECTS(!reply.isMember(jss::status), label);
            BEAST_EXPECTS(!reply.isMember(jss::request), label);

            BEAST_EXPECTS(
                memberOf(error, jss::code) ==
                    (unknown ? rpc::kJsonRpcMethodNotFound : rpc::kJsonRpcServerError),
                label);
            BEAST_EXPECTS(memberOf(error, jss::message) == std::string{c.message}, label);
            BEAST_EXPECTS(memberOf(data, jss::error) == std::string{c.token}, label);
            BEAST_EXPECTS(memberOf(data, jss::error_code) == c.code, label);
            BEAST_EXPECTS(!data.isMember(jss::error_exception), label);
            BEAST_EXPECTS(!data.isMember(jss::status), label);
            BEAST_EXPECTS(data.isMember(jss::error_message) == !c.dataMessage.empty(), label);
            if (!c.dataMessage.empty())
            {
                BEAST_EXPECTS(
                    memberOf(data, jss::error_message) == std::string{c.dataMessage}, label);
            }
        }
    }

    void
    testSpecStatusOfNoPermission()
    {
        testcase("API version 3 answers 403 for noPermission");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};
        using enum boost::beast::http::status;

        // `feature` with `vetoed` needs the admin role, which this port does not give. The
        // handler reads the name as an amendment id.
        json::Value veto(json::ValueType::Object);
        veto[jss::feature] = std::string(64, '0');
        veto[jss::vetoed] = true;

        auto const posted = post(env, atVersion3(makeRequest("feature", veto)));
        auto const& data = memberOf(errorObject(posted.json), jss::data);
        BEAST_EXPECTS(posted.status == forbidden, posted.body);
        BEAST_EXPECTS(memberOf(data, jss::error) == "noPermission", posted.body);

        // With `ripplerpc: "3.0"` below API version 3 the status is the one of the error table.
        auto const legacy = postAtRippleRpc(env, "feature", rpc::kRippleRpcVersion3, veto);
        BEAST_EXPECTS(legacy.status == unauthorized, legacy.body);
        BEAST_EXPECTS(
            memberOf(errorObject(legacy.json), jss::error) == "noPermission", legacy.body);
    }

    void
    testSpecHandlerException()
    {
        testcase("API version 3 reports an exception in a handler as an internal error");

        using namespace jtx;

        // The sink throws at the first trace question after the `doRpcCommand:` line.
        Mutex<ThrowingSinkState> state;
        Env env{
            *this,
            envconfig(),
            std::make_unique<ThrowingLogs>(state, "Server", "doRpcCommand:"),
            beast::Severity::Trace};

        auto const posted = post(env, atVersion3(makeRequest("ping"), json::Value{1}));
        auto const& error = errorObject(posted.json);
        auto const& data = memberOf(error, jss::data);
        BEAST_EXPECTS(static_cast<unsigned>(posted.status) == 500, posted.body);
        BEAST_EXPECTS(memberOf(posted.json, jss::id) == 1, posted.body);
        BEAST_EXPECTS(memberOf(error, jss::code) == rpc::kJsonRpcServerError, posted.body);
        BEAST_EXPECTS(memberOf(data, jss::error) == "internal", posted.body);
        BEAST_EXPECTS(memberOf(data, jss::error_code) == RpcInternal, posted.body);

        // A WebSocket request uses the journal of the `RPCHandler` partition. The sink throws at
        // its first trace question.
        Mutex<ThrowingSinkState> wsState;
        Env wsEnv{
            *this,
            envconfig(),
            std::make_unique<ThrowingLogs>(wsState, "RPCHandler"),
            beast::Severity::Trace};

        json::Value frame = wsFrame("ping", kSpecVersion);
        frame[jss::id] = 1;
        wsState.lock()->arm();
        auto const reply = exchangeWSAsRpc(*this, wsEnv, frame);
        auto const label = to_string(reply);
        auto const& wsError = errorObject(reply);
        auto const& wsData = memberOf(wsError, jss::data);
        BEAST_EXPECTS(memberOf(reply, jss::id) == 1, label);
        BEAST_EXPECTS(memberOf(wsError, jss::code) == rpc::kJsonRpcServerError, label);
        BEAST_EXPECTS(memberOf(wsData, jss::error) == "internal", label);
        BEAST_EXPECTS(memberOf(wsData, jss::error_code) == RpcInternal, label);
        BEAST_EXPECTS(!reply.isMember(jss::request), label);
    }

    void
    testSpecNotices()
    {
        testcase("API version 3 has each notice at the top level of the reply");

        using namespace jtx;
        Env env{*this};

        // `sign` reports `deprecated` also when it fails. The request has no key and no
        // transaction.
        {
            auto const posted = post(env, atVersion3(makeRequest("sign")));
            auto const& data = memberOf(errorObject(posted.json), jss::data);
            BEAST_EXPECTS(memberOf(data, jss::error) == "invalidParams", posted.body);
            BEAST_EXPECTS(posted.json.isMember(jss::deprecated), posted.body);
            BEAST_EXPECTS(!data.isMember(jss::deprecated), posted.body);
        }

        // `ledger` reports a `warnings` array for a deprecated field of a request that succeeds.
        {
            auto const posted = post(env, atVersion3(deprecatedLedgerRequest()));
            auto const& warnings = memberOf(posted.json, jss::warnings);
            BEAST_EXPECTS(posted.status == kOk, posted.body);
            BEAST_EXPECTS(posted.json.isMember(jss::result), posted.body);
            if (BEAST_EXPECTS(warnings.isArray() && warnings.size() == 1, posted.body))
            {
                BEAST_EXPECTS(
                    memberOf(warnings[0u], jss::id) == WarnRpcFieldsDeprecated, posted.body);
            }
            BEAST_EXPECTS(!memberOf(posted.json, jss::result).isMember(jss::warnings), posted.body);
        }
    }

    void
    testSpecLoadNotice()
    {
        testcase("API version 3 reports the load notice as an entry of warnings");

        using namespace jtx;

        // Sends one request from a client in the warning band. Each request has a server of its
        // own, because a client gets one load notice in each second.
        auto const inWarningBand = [this](json::Value const& request) {
            Env env{*this, envconfig(noAdmin)};
            auto const usage = chargeEndpoint(env, 2 * resource::kWarningThreshold);
            return post(env, request);
        };
        // Checks that the top-level `warnings` has `size` entries and that the last one is the
        // load notice.
        auto const expectLoadNotice = [this](HttpReply const& posted, unsigned size) {
            auto const& warnings = memberOf(posted.json, jss::warnings);
            if (!BEAST_EXPECTS(warnings.isArray() && warnings.size() == size, posted.body))
                return;
            BEAST_EXPECTS(isLoadWarning(warnings[size - 1]), posted.body);
            BEAST_EXPECTS(!posted.json.isMember(jss::warning), posted.body);
        };

        // The load notice alone.
        {
            auto const posted = inWarningBand(atVersion3(makeRequest("ping")));
            auto const& result = memberOf(posted.json, jss::result);
            BEAST_EXPECTS(posted.status == kOk, posted.body);
            expectLoadNotice(posted, 1);
            BEAST_EXPECTS(!result.isMember(jss::warning), posted.body);
            BEAST_EXPECTS(!result.isMember(jss::warnings), posted.body);
        }

        // The load notice follows the entry of the command.
        {
            auto const posted = inWarningBand(atVersion3(deprecatedLedgerRequest()));
            BEAST_EXPECTS(posted.status == kOk, posted.body);
            expectLoadNotice(posted, 2);
            BEAST_EXPECTS(
                memberOf(memberOf(posted.json, jss::warnings)[0u], jss::id) ==
                    WarnRpcFieldsDeprecated,
                posted.body);
        }

        // An error reply has the load notice too, and not in `data`.
        {
            json::Value params(json::ValueType::Object);
            params[jss::account] = "bogus";
            auto const posted = inWarningBand(atVersion3(makeRequest("account_info", params)));
            auto const& data = memberOf(errorObject(posted.json), jss::data);
            BEAST_EXPECTS(memberOf(data, jss::error) == "actMalformed", posted.body);
            expectLoadNotice(posted, 1);
            BEAST_EXPECTS(!data.isMember(jss::warnings), posted.body);
        }

        // Versions 1 and 2 have `warning: "load"` in the result.
        for (auto const apiVersion : {1u, 2u})
        {
            json::Value params(json::ValueType::Object);
            params[jss::api_version] = apiVersion;
            auto const posted = inWarningBand(makeRequest("ping", params));
            auto const& result = memberOf(posted.json, jss::result);
            BEAST_EXPECTS(memberOf(result, jss::warning) == jss::load, posted.body);
            BEAST_EXPECTS(!posted.json.isMember(jss::warnings), posted.body);
            BEAST_EXPECTS(!result.isMember(jss::warnings), posted.body);
        }
    }

    void
    testSpecRejectsALoneRequest()
    {
        testcase("API version 3 answers a rejected request with an error object");

        using namespace jtx;
        Env env{*this};

        auto const withParams = [](json::Value params) {
            json::Value request;
            request[jss::method] = "ping";
            request[jss::params] = std::move(params);
            return request;
        };
        auto const withMethod = [](json::Value method) {
            json::Value request;
            request[jss::method] = std::move(method);
            return request;
        };
        json::Value noMethod;
        noMethod[jss::params] = json::ValueType::Object;
        json::Value twoMethods(json::ValueType::Object);
        twoMethods[jss::method] = "ping";
        json::Value numberInParams(json::ValueType::Object);
        numberInParams[jss::method] = 5;
        json::Value oneString(json::ValueType::Array);
        oneString.append("not an object");

        // Each request is sent as it is and at version 3 with an `id`. Below version 3 a request
        // is refused with a plain text, or it reaches the handler lookup: then the reply has an
        // error token, or the result of the handler.
        struct Case
        {
            std::string_view label;
            json::Value request;
            std::string_view legacyText;   ///< The text of the refusal, or empty.
            std::string_view legacyError;  ///< The error token of the reply, or empty.
            json::Int code;
            std::string_view reason;
        };
        std::vector<Case> const cases{
            {
                .label = "no method",
                .request = noMethod,
                .legacyText = "Null method",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "Missing method",
            },
            {
                .label = "null method",
                .request = withMethod(json::Value()),
                .legacyText = "Null method",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "Missing method",
            },
            {
                .label = "method is a number",
                .request = withMethod(1),
                .legacyText = "method is not string",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "method is not a string",
            },
            {
                .label = "empty method",
                .request = withMethod(""),
                .legacyText = "method is empty",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "method is empty",
            },
            {
                .label = "two methods",
                .request = makeRequest("server_info", twoMethods),
                .legacyText = {},
                .legacyError = "unknownCmd",
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "command and method disagree",
            },
            {
                .label = "method in params is a number",
                .request = makeRequest("ping", numberInParams),
                .legacyText = {},
                .legacyError = "unknownCmd",
                .code = rpc::kJsonRpcInvalidRequest,
                .reason = "method is not a string",
            },
            {
                .label = "params is a string",
                .request = withParams("params"),
                .legacyText = "params unparsable",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidParams,
                .reason = "params unparsable",
            },
            {
                .label = "params holds a string",
                .request = withParams(oneString),
                .legacyText = "params unparsable",
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidParams,
                .reason = "params unparsable",
            },
            {
                .label = "params is null",
                .request = withParams(json::Value()),
                .legacyText = {},
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidParams,
                .reason = "params unparsable",
            },
            {
                .label = "params is an empty string",
                .request = withParams(""),
                .legacyText = {},
                .legacyError = {},
                .code = rpc::kJsonRpcInvalidParams,
                .reason = "params unparsable",
            },
        };
        for (auto const& c : cases)
        {
            auto const legacy = post(env, c.request);
            auto const legacyLabel = std::format("{}: {}", c.label, legacy.body);
            if (c.legacyText.empty())
            {
                auto const& result = memberOf(legacy.json, jss::result);
                BEAST_EXPECTS(legacy.status == kOk, legacyLabel);
                if (c.legacyError.empty())
                {
                    BEAST_EXPECTS(memberOf(result, jss::status) == jss::success, legacyLabel);
                }
                else
                {
                    BEAST_EXPECTS(
                        memberOf(result, jss::error) == std::string{c.legacyError}, legacyLabel);
                }
            }
            else
            {
                BEAST_EXPECTS(legacy.status == kBadRequest, legacyLabel);
                BEAST_EXPECTS(legacy.body == std::format("{}\r\n", c.legacyText), legacyLabel);
            }

            auto const spec = post(env, atVersion3(c.request, json::Value{4}));
            BEAST_EXPECTS(spec.status == kBadRequest, std::string{c.label});
            BEAST_EXPECTS(memberOf(spec.json, jss::id) == 4, std::string{c.label});
            expectSpecError(*this, spec.json, c.code, c.reason, c.label);
        }
    }

    void
    testSpecRejectsAnUnusableId()
    {
        testcase("API version 3 refuses an id that is not a string, a number or null");

        using namespace jtx;
        Env env{*this};

        // The reply has a null `id`. Version 1 serves the same request.
        for (auto const& [label, id] : unusableIds())
        {
            json::Value request = makeRequest("ping");
            request[jss::id] = id;

            auto const refused = post(env, atVersion3(request));
            BEAST_EXPECTS(refused.status == kBadRequest, std::string{label});
            BEAST_EXPECTS(to_string(refused.json) == kUnusableIdReply, refused.body);

            auto const served = post(env, request);
            BEAST_EXPECTS(served.status == kOk, std::string{label});
            BEAST_EXPECTS(
                memberOf(memberOf(served.json, jss::result), jss::status) == jss::success,
                served.body);
        }
    }

    void
    testSpecCheckOrder()
    {
        testcase("API version 3 checks the id, then the method, then the role");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};

        // `ledger_accept` needs the admin role, which no port of this server gives. The body is a
        // JSON-RPC request and a WebSocket message at the same time.
        json::Value const adminOnly = atVersion3(makeRequest("ledger_accept"), json::Value{4});
        using enum boost::beast::http::status;

        // Sends a request on the two transports. The two replies must be equal, and the reply of
        // the JSON-RPC transport is returned.
        auto const onBoth = [this, &env](json::Value const& request) {
            auto posted = post(env, request);
            auto const ws = exchangeWSAsRpc(*this, env, request);
            BEAST_EXPECTS(ws == posted.json, std::format("{} / {}", posted.body, to_string(ws)));
            return posted;
        };

        // The role alone. The role is that of the method, also beside a `command` that is null.
        {
            auto const posted = onBoth(adminOnly);
            BEAST_EXPECTS(posted.status == forbidden, posted.body);
            BEAST_EXPECTS(memberOf(posted.json, jss::id) == 4, posted.body);
            expectSpecError(*this, posted.json, rpc::kJsonRpcForbidden, "Forbidden");

            json::Value message = adminOnly;
            message[jss::command] = json::Value();
            auto const ws = exchangeWSAsRpc(*this, env, message);
            BEAST_EXPECTS(ws == posted.json, to_string(ws));
        }

        // The method is checked before the role.
        {
            json::Value request = adminOnly;
            request[jss::params][0u][jss::method] = "ping";
            auto const posted = post(env, request);
            BEAST_EXPECTS(posted.status == bad_request, posted.body);
            expectSpecError(
                *this, posted.json, rpc::kJsonRpcInvalidRequest, "command and method disagree");

            // The second name of a WebSocket message is `command`.
            json::Value message = adminOnly;
            message[jss::command] = "ping";
            auto const ws = exchangeWSAsRpc(*this, env, message);
            BEAST_EXPECTS(ws == posted.json, to_string(ws));

            // At version 2 a WebSocket message does not name a second method in its parameters,
            // and the role is reported as an XRPL error with the message.
            request[jss::api_version] = 2u;
            auto const wsLegacy = exchangeWS(*this, env, request);
            BEAST_EXPECTS(memberOf(wsLegacy, jss::error) == "forbidden", to_string(wsLegacy));
            BEAST_EXPECTS(memberOf(wsLegacy, jss::status) == jss::error, to_string(wsLegacy));
            BEAST_EXPECTS(
                memberOf(memberOf(wsLegacy, jss::request), jss::method) == "ledger_accept",
                to_string(wsLegacy));
        }

        // The `id` is checked before the method and before the role.
        {
            json::Value request = adminOnly;
            request[jss::id] = json::ValueType::Object;
            auto const forbiddenMethod = onBoth(request);
            BEAST_EXPECTS(forbiddenMethod.status == bad_request, forbiddenMethod.body);
            BEAST_EXPECTS(
                to_string(forbiddenMethod.json) == kUnusableIdReply, forbiddenMethod.body);

            request[jss::method] = 1;
            auto const badMethod = onBoth(request);
            BEAST_EXPECTS(to_string(badMethod.json) == kUnusableIdReply, badMethod.body);
        }

        // A client at or above the drop threshold is refused before each of these checks.
        {
            auto const usage = overloadEndpoint(env);
            json::Value request = adminOnly;
            request[jss::id] = json::ValueType::Object;
            auto const posted = post(env, request);
            BEAST_EXPECTS(posted.status == service_unavailable, posted.body);
            BEAST_EXPECTS(memberOf(posted.json, jss::id).isNull(), posted.body);
            expectSpecError(
                *this, posted.json, rpc::kJsonRpcServerOverloaded, "Server is overloaded");
        }
    }

    void
    testWSSpecEnvelope()
    {
        testcase("API version 3 answers a WebSocket request with a JSON-RPC 2.0 response object");

        using namespace jtx;
        Env env{*this};

        // A success has `type`, and the `id` of the message, or null.
        for (auto const withId : {true, false})
        {
            json::Value request = wsFrame("ledger_closed", kSpecVersion);
            if (withId)
                request[jss::id] = "abc";
            auto const reply = exchangeWSAsRpc(*this, env, request);
            auto const label = to_string(reply);
            auto const& result = memberOf(reply, jss::result);

            BEAST_EXPECTS(memberOf(reply, jss::jsonrpc) == rpc::kJsonRpcVersion, label);
            BEAST_EXPECTS(reply.isMember(jss::id), label);
            BEAST_EXPECTS(
                withId ? memberOf(reply, jss::id) == "abc" : memberOf(reply, jss::id).isNull(),
                label);
            BEAST_EXPECTS(result.isMember(jss::ledger_hash), label);
            BEAST_EXPECTS(!result.isMember(jss::status), label);
            // The three members of a JSON-RPC 2.0 response object.
            BEAST_EXPECTS(reply.size() == 3, label);
        }

        // An error of a handler is the reply of the JSON-RPC transport.
        {
            json::Value params(json::ValueType::Object);
            params[jss::account] = "bogus";
            auto const posted =
                post(env, atVersion3(makeRequest("account_info", params), json::Value{1}));

            json::Value request = wsFrame("account_info", kSpecVersion);
            request[jss::account] = "bogus";
            request[jss::id] = 1;
            auto const reply = exchangeWSAsRpc(*this, env, request);
            auto const label = to_string(reply);
            auto const& data = memberOf(errorObject(reply), jss::data);

            BEAST_EXPECTS(memberOf(data, jss::error) == "actMalformed", label);
            BEAST_EXPECTS(memberOf(data, jss::error_code) == RpcActMalformed, label);
            BEAST_EXPECTS(reply == posted.json, std::format("{} / {}", label, posted.body));
        }

        // Versions 1 and 2 have the legacy shape.
        for (auto const apiVersion : {1u, 2u})
        {
            auto const reply = exchangeWS(*this, env, wsFrame("ledger_closed", apiVersion));
            auto const label = to_string(reply);
            BEAST_EXPECTS(memberOf(reply, jss::status) == jss::success, label);
            BEAST_EXPECTS(memberOf(reply, jss::type) == jss::response, label);
            BEAST_EXPECTS(memberOf(reply, jss::api_version) == apiVersion, label);
            BEAST_EXPECTS(!reply.isMember(jss::jsonrpc), label);
        }

        // A version that the server does not serve gets the legacy shape, also for a message with
        // no method.
        for (auto const withCommand : {true, false})
        {
            json::Value request = wsFrame("ping", 99u);
            if (!withCommand)
                request.removeMember(jss::command);
            auto const reply = exchangeWS(*this, env, request);
            auto const label = to_string(reply);
            BEAST_EXPECTS(memberOf(reply, jss::error) == "invalid_API_version", label);
            BEAST_EXPECTS(memberOf(reply, jss::status) == jss::error, label);
            BEAST_EXPECTS(memberOf(reply, jss::request) == request, label);
        }
    }

    void
    testSpecMethodRejectionsOnBothTransports()
    {
        testcase("API version 3 gives one reason for a method problem on the two transports");

        using namespace jtx;
        Env env{*this};

        // The two transports get the same body. At version 3 the two replies are equal. Below it
        // the WebSocket transport answers a token.
        struct Case
        {
            std::string_view label;
            bool named;                    ///< Whether the body has a `method` member.
            json::Value method;            ///< The value of the member.
            std::string_view legacyToken;  ///< The WebSocket error below version 3.
            std::string_view reason;
        };
        std::vector<Case> const cases{
            {
                .label = "no method",
                .named = false,
                .method = json::Value(),
                .legacyToken = "missingCommand",
                .reason = "Missing method",
            },
            {
                .label = "null method",
                .named = true,
                .method = json::Value(),
                .legacyToken = "missingCommand",
                .reason = "Missing method",
            },
            {
                .label = "method is a number",
                .named = true,
                .method = json::Value{7},
                .legacyToken = "missingCommand",
                .reason = "method is not a string",
            },
            {
                .label = "empty method",
                .named = true,
                .method = json::Value{""},
                .legacyToken = "unknownCmd",
                .reason = "method is empty",
            },
        };
        for (auto const& c : cases)
        {
            for (auto const apiVersion : {1u, 2u, kSpecVersion})
            {
                json::Value body;
                body[jss::api_version] = apiVersion;
                body[jss::id] = 1;
                if (c.named)
                    body[jss::method] = c.method;

                if (!rpc::isSpecVersion(apiVersion))
                {
                    auto const ws = exchangeWS(*this, env, body);
                    auto const label =
                        std::format("{} v{}: {}", c.label, apiVersion, to_string(ws));
                    BEAST_EXPECTS(memberOf(ws, jss::error) == std::string{c.legacyToken}, label);
                    BEAST_EXPECTS(memberOf(ws, jss::status) == jss::error, label);
                    BEAST_EXPECTS(memberOf(ws, jss::request) == body, label);
                    continue;
                }

                auto const posted = post(env, body);
                auto const ws = exchangeWSAsRpc(*this, env, body);
                auto const label = std::format("{}: {} / {}", c.label, posted.body, to_string(ws));
                expectSpecError(*this, ws, rpc::kJsonRpcInvalidRequest, c.reason, label);
                BEAST_EXPECTS(memberOf(ws, jss::id) == 1, label);
                BEAST_EXPECTS(ws == posted.json, label);
            }
        }
    }

    void
    testWSSpecRejections()
    {
        testcase("API version 3 answers a rejected WebSocket request with an error object");

        using namespace jtx;
        Env env{*this};

        // The names of a WebSocket message are `command` and `method`. Each message is sent at
        // version 2, where the reply is the token `missingCommand`, and at version 3.
        auto const named = [](json::Value command) {
            json::Value request(json::ValueType::Object);
            request[jss::id] = 1;
            request[jss::command] = std::move(command);
            return request;
        };
        auto const twoNames = [&named](json::Value command, json::Value method) {
            json::Value request = named(std::move(command));
            request[jss::method] = std::move(method);
            return request;
        };
        struct Case
        {
            std::string_view label;
            json::Value request;
            std::string_view reason;
        };
        std::vector<Case> const cases{
            {
                .label = "command is a number",
                .request = named(7),
                .reason = "method is not a string",
            },
            {
                .label = "command is null",
                .request = named(json::Value()),
                .reason = "Missing method",
            },
            {
                .label = "method is a number beside command",
                .request = twoNames("ping", 7),
                .reason = "method is not a string",
            },
            {
                .label = "command and method are null",
                .request = twoNames(json::Value(), json::Value()),
                .reason = "Missing method",
            },
            {
                .label = "two names that differ",
                .request = twoNames("ping", "server_info"),
                .reason = "command and method disagree",
            },
        };
        for (auto const& c : cases)
        {
            json::Value request = c.request;
            request[jss::api_version] = 2u;
            auto const legacy = exchangeWS(*this, env, request);
            auto const legacyLabel = std::format("{}: {}", c.label, to_string(legacy));
            BEAST_EXPECTS(memberOf(legacy, jss::error) == "missingCommand", legacyLabel);
            BEAST_EXPECTS(memberOf(legacy, jss::status) == jss::error, legacyLabel);

            request[jss::api_version] = kSpecVersion;
            auto const reply = exchangeWSAsRpc(*this, env, request);
            BEAST_EXPECTS(memberOf(reply, jss::id) == 1, std::string{c.label});
            expectSpecError(*this, reply, rpc::kJsonRpcInvalidRequest, c.reason, c.label);
        }

        // Two names that agree are one method.
        {
            json::Value request = twoNames("ping", "ping");
            request[jss::api_version] = kSpecVersion;
            auto const reply = exchangeWSAsRpc(*this, env, request);
            BEAST_EXPECTS(memberOf(reply, jss::result).isObject(), to_string(reply));
        }

        // A name that is null is an absent name, so the other name is the method. Version 2
        // refuses the message.
        for (auto const& message :
             {twoNames(json::Value(), "ping"), twoNames("ping", json::Value())})
        {
            json::Value request = message;
            request[jss::api_version] = 2u;
            auto const legacy = exchangeWS(*this, env, request);
            BEAST_EXPECTS(memberOf(legacy, jss::error) == "missingCommand", to_string(legacy));

            request[jss::api_version] = kSpecVersion;
            auto const reply = exchangeWSAsRpc(*this, env, request);
            BEAST_EXPECTS(memberOf(reply, jss::result).isMember(jss::role), to_string(reply));
        }

        // The JSON-RPC transport has the same rule for a `method` in the parameters.
        {
            json::Value params(json::ValueType::Object);
            params[jss::method] = json::Value();
            auto const posted = post(env, atVersion3(makeRequest("ping", params)));
            BEAST_EXPECTS(posted.status == kOk, posted.body);
            BEAST_EXPECTS(memberOf(posted.json, jss::result).isMember(jss::role), posted.body);
        }

        // The reply to an `id` that the specification does not allow has a null `id`. Version 1
        // serves the same message and echoes the `id`.
        for (auto const& [label, id] : unusableIds())
        {
            json::Value request = named("ping");
            request[jss::id] = id;

            auto const served = exchangeWS(*this, env, request);
            BEAST_EXPECTS(memberOf(served, jss::status) == jss::success, std::string{label});
            BEAST_EXPECTS(memberOf(served, jss::id) == id, std::string{label});

            request[jss::api_version] = kSpecVersion;
            auto const refused = exchangeWSAsRpc(*this, env, request);
            BEAST_EXPECTS(to_string(refused) == kUnusableIdReply, to_string(refused));
        }
    }

    void
    testWSSpecLoadNotice()
    {
        testcase("API version 3 keeps the warning of a command beside the load notice");

        using namespace jtx;

        // `wallet_propose` reports a `warning` for a weak passphrase, and it needs the admin
        // role. On a port with an admin password the connection has a resource limit, and the
        // message has the role. Each message has a server of its own, because a client gets one
        // load notice in each second.
        auto const inWarningBand = [this](json::Value request) {
            Env env{*this, envconfig(withAdminCredentials, Sections::kPortWs)};
            auto const usage = chargeEndpoint(env, 2 * resource::kWarningThreshold);
            request[jss::admin_user] = kConfiguredUser;
            request[jss::admin_password] = kConfiguredPassword;
            return exchangeWS(*this, env, request);
        };
        auto const walletPropose = [](unsigned apiVersion) {
            json::Value request = wsFrame("wallet_propose", apiVersion);
            request[jss::passphrase] = "abc";
            return request;
        };
        auto const isWeakKeyWarning = [](json::Value const& warning) {
            return warning.isString() &&
                warning.asString().starts_with("This wallet was generated using a user-supplied");
        };

        // Version 3: the two notices are at the top level, each in its own member.
        {
            auto const reply = inWarningBand(walletPropose(kSpecVersion));
            auto const label = to_string(reply);
            auto const& result = memberOf(reply, jss::result);
            auto const& warnings = memberOf(reply, jss::warnings);
            BEAST_EXPECTS(result.isMember(jss::master_seed), label);
            BEAST_EXPECTS(isWeakKeyWarning(memberOf(reply, jss::warning)), label);
            BEAST_EXPECTS(!result.isMember(jss::warning), label);
            if (BEAST_EXPECTS(warnings.isArray() && warnings.size() == 1, label))
                BEAST_EXPECTS(isLoadWarning(warnings[0u]), label);
        }

        // An error reply at version 3 has the load notice too.
        {
            auto const reply = inWarningBand(wsFrame("account_info", kSpecVersion));
            auto const label = to_string(reply);
            auto const& data = memberOf(errorObject(reply), jss::data);
            auto const& warnings = memberOf(reply, jss::warnings);
            BEAST_EXPECTS(memberOf(data, jss::error) == "invalidParams", label);
            BEAST_EXPECTS(!reply.isMember(jss::warning), label);
            BEAST_EXPECTS(!data.isMember(jss::warnings), label);
            if (BEAST_EXPECTS(warnings.isArray() && warnings.size() == 1, label))
                BEAST_EXPECTS(isLoadWarning(warnings[0u]), label);
        }

        // Versions 1 and 2: `warning: "load"` at the top level, and the warning of the command
        // in the result.
        for (auto const apiVersion : {1u, 2u})
        {
            auto const reply = inWarningBand(walletPropose(apiVersion));
            auto const label = to_string(reply);
            BEAST_EXPECTS(memberOf(reply, jss::warning) == jss::load, label);
            BEAST_EXPECTS(
                isWeakKeyWarning(memberOf(memberOf(reply, jss::result), jss::warning)), label);
            BEAST_EXPECTS(!reply.isMember(jss::warnings), label);
        }
    }

    void
    testSpecRejectsInsideABatch()
    {
        testcase("API version 3 answers a rejected batch entry with an error object");

        using namespace jtx;
        Env env{*this};

        // Each entry names its version at its top level.
        auto const entry = [](json::Value method, json::Value id) {
            json::Value request;
            request[jss::method] = std::move(method);
            request[jss::api_version] = kSpecVersion;
            request[jss::id] = std::move(id);
            return request;
        };
        json::Value twoMethods = entry("server_info", 3);
        twoMethods[jss::params][0u][jss::method] = "ping";

        // A rejected entry has the `id` of the entry.
        struct Case
        {
            std::string_view label;
            json::Value entry;
            std::string_view reason;
            json::Value id;
        };
        std::vector<Case> const rejected{
            {
                .label = "method is a number",
                .entry = entry(1, 1),
                .reason = "method is not a string",
                .id = 1,
            },
            {
                .label = "two methods",
                .entry = twoMethods,
                .reason = "command and method disagree",
                .id = 3,
            },
        };

        std::vector<json::Value> entries;
        entries.reserve(rejected.size() + 1);
        for (auto const& c : rejected)
            entries.push_back(c.entry);
        entries.push_back(entry("ping", 6));

        // A rejected entry does not stop the entries after it.
        auto const posted = post(env, makeArray(entries));
        auto const& replies = expectEntries(*this, posted, entries.size(), posted.body);
        if (replies.size() != entries.size())
            return;

        for (unsigned i = 0; i < rejected.size(); ++i)
        {
            auto const& c = rejected[i];
            expectSpecError(*this, replies[i], rpc::kJsonRpcInvalidRequest, c.reason, c.label);
            BEAST_EXPECTS(memberOf(replies[i], jss::id) == c.id, std::string{c.label});
        }

        auto const at = static_cast<unsigned>(rejected.size());
        BEAST_EXPECTS(memberOf(replies[at], jss::id) == 6, posted.body);
        BEAST_EXPECTS(memberOf(replies[at], jss::result).isObject(), posted.body);
    }

    void
    testSpecBatchOverload()
    {
        testcase("Each entry of a version 3 batch from a sender at the drop threshold is refused");

        using namespace jtx;
        Env env{*this, envconfig(noAdmin)};
        auto const usage = overloadEndpoint(env);

        json::Value ping(json::ValueType::Object);
        ping[jss::method] = "ping";
        ping[jss::id] = 2;
        std::vector<json::Value> const entries{atVersion3(ping), 7, ping, ping};

        // The reply has one entry for each entry of the request.
        auto const posted = post(env, makeArray(entries));
        auto const& replies = expectEntries(*this, posted, entries.size(), posted.body);
        BEAST_EXPECTS(posted.status == kOk, posted.body);
        for (auto const i : {0u, 2u, 3u})
        {
            if (i >= replies.size())
                break;
            expectSpecError(
                *this, replies[i], rpc::kJsonRpcServerOverloaded, "Server is overloaded");
            BEAST_EXPECTS(memberOf(replies[i], jss::id) == 2, posted.body);
        }
        // An entry that is rejected before its role is read has its own reason.
        if (replies.size() > 1)
        {
            expectSpecError(
                *this, replies[1u], rpc::kJsonRpcInvalidRequest, "Request is not a JSON object");
        }
    }

    void
    testArrayBatchAnswersEachEntry()
    {
        testcase("API version 3 serves an array as a batch");

        using namespace jtx;
        Env env{*this};

        // An entry is a request of its own. Its `id` is at its top level and its arguments are
        // in `params`.
        auto const entry = [](std::string_view method, json::Value const& id) {
            return atVersion3(makeRequest(method), id);
        };
        json::Value noVersion = makeRequest("ping");
        noVersion[jss::id] = 2;
        json::Value inParams;
        inParams[jss::method] = "ledger_closed";
        inParams[jss::api_version] = kSpecVersion;
        inParams[jss::params] = json::Value{json::ValueType::Object};
        inParams[jss::id] = 3;
        json::Value badParams = entry("ping", 5);
        badParams[jss::params] = "x";
        json::Value unserved = entry("ping", 6);
        unserved[jss::api_version] = 99u;
        // An entry with no `params` member has no arguments. A member at its top level is not an
        // argument.
        json::Value flat;
        flat[jss::method] = "account_info";
        flat[jss::account] = env.master.human();
        flat[jss::api_version] = kSpecVersion;
        flat[jss::id] = 7;

        std::vector<json::Value> const entries{
            entry("ledger_closed", 1),
            noVersion,
            inParams,
            entry("ping", json::ValueType::Object),
            json::Value{7},
            badParams,
            unserved,
            flat,
            makeRequest("ping"),
        };

        // The order of the entries does not change a reply. No entry decides alone how the
        // others are served.
        for (auto const reversed : {false, true})
        {
            std::vector<json::Value> ordered{entries};
            if (reversed)
                std::ranges::reverse(ordered);

            auto const posted = post(env, makeArray(ordered));
            auto const label = std::format("reversed {}: {}", reversed, posted.body);
            auto const& replies = expectEntries(*this, posted, entries.size(), label);
            auto const at = [&](unsigned i) -> json::Value const& {
                // A reply of another size has no entry to read.
                if (replies.size() != entries.size())
                    return json::Value::kNull;
                return replies[reversed ? replies.size() - 1 - i : i];
            };

            BEAST_EXPECTS(memberOf(at(0), jss::id) == 1, label);
            BEAST_EXPECTS(memberOf(at(0), jss::result).isMember(jss::ledger_hash), label);
            BEAST_EXPECTS(memberOf(at(0), jss::jsonrpc) == rpc::kJsonRpcVersion, label);

            // An entry that names no version is served at the version of the batch.
            BEAST_EXPECTS(memberOf(at(1), jss::id) == 2, label);
            BEAST_EXPECTS(memberOf(at(1), jss::result).isObject(), label);
            BEAST_EXPECTS(memberOf(at(1), jss::jsonrpc) == rpc::kJsonRpcVersion, label);

            BEAST_EXPECTS(memberOf(at(2), jss::id) == 3, label);
            BEAST_EXPECTS(memberOf(at(2), jss::result).isMember(jss::ledger_hash), label);

            BEAST_EXPECTS(to_string(at(3)) == kUnusableIdReply, label);

            expectSpecError(
                *this, at(4), rpc::kJsonRpcInvalidRequest, "Request is not a JSON object", label);
            BEAST_EXPECTS(memberOf(at(4), jss::id).isNull(), label);

            expectSpecError(*this, at(5), rpc::kJsonRpcInvalidParams, "params unparsable", label);
            BEAST_EXPECTS(memberOf(at(5), jss::id) == 5, label);

            expectSpecError(*this, at(6), rpc::kJsonRpcWrongVersion, "invalid_API_version", label);
            BEAST_EXPECTS(memberOf(at(6), jss::id) == 6, label);

            auto const& flatError = errorObject(at(7));
            BEAST_EXPECTS(memberOf(at(7), jss::id) == 7, label);
            BEAST_EXPECTS(
                memberOf(memberOf(flatError, jss::data), jss::error) == "invalidParams", label);
            BEAST_EXPECTS(memberOf(flatError, jss::message) == "Missing field 'account'.", label);

            // An entry with no `id` gets a reply with a null `id`.
            BEAST_EXPECTS(at(8).isMember(jss::id) && memberOf(at(8), jss::id).isNull(), label);
            BEAST_EXPECTS(memberOf(at(8), jss::result).isObject(), label);
        }
    }

    void
    testArrayBatchWithoutVersion3()
    {
        testcase("A server that does not serve API version 3 refuses an array");

        using namespace jtx;
        Env noBeta{*this, envconfig(noBetaApi)};

        // The array names only a version that the server does not serve.
        auto const posted = postText(noBeta, R"([{"method":"ping","api_version":3}])");
        BEAST_EXPECTS(posted.status == kBadRequest, posted.body);
        BEAST_EXPECTS(memberOf(posted.json, jss::id).isNull(), posted.body);
        expectSpecError(*this, posted.json, rpc::kJsonRpcWrongVersion, "invalid_API_version");
    }

    void
    testOldSubscriptionNamesAreRefused()
    {
        testcase("API version 3 refuses the old names of subscribe and unsubscribe");

        using namespace jtx;
        Env env{*this};

        json::Value book(json::ValueType::Object);
        book[jss::taker_pays][jss::currency] = "XRP";
        book[jss::taker_gets][jss::currency] = "USD";
        book[jss::taker_gets][jss::issuer] = env.master.human();
        auto const bookWith = [&book](json::StaticString const& name) {
            json::Value params(json::ValueType::Object);
            params[jss::books][0u] = book;
            params[jss::books][0u][name] = true;
            return params;
        };
        json::Value stream(json::ValueType::Object);
        stream[jss::streams][0u] = "rt_transactions";
        json::Value accounts(json::ValueType::Object);
        accounts[jss::rt_accounts][0u] = env.master.human();
        json::Value notABook(json::ValueType::Object);
        notABook[jss::books][0u] = 1;

        // Sends the parameters with a command and a version on a new connection.
        auto const send = [&](std::string_view command, json::Value frame, unsigned apiVersion) {
            frame[jss::command] = std::string{command};
            frame[jss::api_version] = apiVersion;
            return outcomeOf(exchangeWS(*this, env, frame));
        };

        struct Case
        {
            std::string_view label;
            json::Value params;
            std::string_view subscribe;    ///< What `subscribe` shows at version 3.
            std::string_view unsubscribe;  ///< What `unsubscribe` shows at version 3.
            std::string_view below3;       ///< What the two commands show at versions 1 and 2.
        };
        constexpr std::string_view kStream =
            "invalidParams: Stream 'rt_transactions' is not supported. Use "
            "'transactions_proposed'.";
        constexpr std::string_view kAccounts =
            "invalidParams: Field 'rt_accounts' is not supported. Use 'accounts_proposed'.";
        constexpr std::string_view kBothSides =
            "invalidParams: Field 'both_sides' is not supported. Use 'both'.";
        constexpr std::string_view kInvalidParams = "invalidParams: Invalid parameters.";
        std::vector<Case> const cases{
            {
                .label = "rt_transactions",
                .params = stream,
                .subscribe = kStream,
                .unsubscribe = kStream,
                .below3 = "success",
            },
            {
                .label = "rt_accounts",
                .params = accounts,
                .subscribe = kAccounts,
                .unsubscribe = kAccounts,
                .below3 = "success",
            },
            {
                .label = "both_sides",
                .params = bookWith(jss::both_sides),
                .subscribe = kBothSides,
                .unsubscribe = kBothSides,
                .below3 = "success",
            },
            // `unsubscribe` does not read `state_now`.
            {
                .label = "state_now",
                .params = bookWith(jss::state_now),
                .subscribe = "invalidParams: Field 'state_now' is not supported. Use 'snapshot'.",
                .unsubscribe = "success",
                .below3 = "success",
            },
            // A `books` entry that is not an object has no old name. The two commands refuse it
            // with their own check at every version.
            {
                .label = "a book that is not an object",
                .params = notABook,
                .subscribe = kInvalidParams,
                .unsubscribe = kInvalidParams,
                .below3 = "invalidParams",
            },
        };
        for (auto const& c : cases)
        {
            BEAST_EXPECTS(send("subscribe", c.params, kSpecVersion) == c.subscribe, c.label);
            BEAST_EXPECTS(send("unsubscribe", c.params, kSpecVersion) == c.unsubscribe, c.label);

            // Versions 1 and 2 do not refuse an old name.
            for (auto const apiVersion : {1u, 2u})
            {
                BEAST_EXPECTS(send("subscribe", c.params, apiVersion) == c.below3, c.label);
                BEAST_EXPECTS(send("unsubscribe", c.params, apiVersion) == c.below3, c.label);
            }
        }

        // Version 3 serves the name that replaces each old name.
        json::Value renamed(json::ValueType::Object);
        renamed[jss::streams][0u] = "transactions_proposed";
        renamed[jss::accounts_proposed][0u] = env.master.human();
        renamed[jss::books][0u] = book;
        renamed[jss::books][0u][jss::both] = true;
        renamed[jss::books][0u][jss::snapshot] = true;
        BEAST_EXPECT(send("subscribe", renamed, kSpecVersion) == "success");
        BEAST_EXPECT(send("unsubscribe", renamed, kSpecVersion) == "success");

        // The refusal fixes no API version for the connection.
        RawWebSocket ws{env};
        json::Value refused = wsFrame("subscribe", kSpecVersion);
        refused[jss::rt_accounts][0u] = env.master.human();
        BEAST_EXPECT(outcomeOf(exchangeWS(*this, ws, to_string(refused))) == kAccounts);
        json::Value served = wsFrame("subscribe", 2u);
        served[jss::streams][0u] = "ledger";
        BEAST_EXPECT(outcomeOf(exchangeWS(*this, ws, to_string(served))) == "success");
    }

    void
    testALoginOutsideTheUrlFieldsIsRefused()
    {
        testcase(
            "API version 3 refuses a webhook login that is not in url_username and "
            "url_password");

        using namespace jtx;
        // Receives each post of the subscription.
        StandInHttpServer const webhook;
        Env env{*this};

        auto const send = [&](std::string_view method, json::Value const& params, unsigned v) {
            return post(env, requestAt(method, params, v));
        };
        auto const urlParams = [](std::string const& url) {
            json::Value params(json::ValueType::Object);
            params[jss::url] = url;
            params[jss::streams][0u] = "ledger";
            return params;
        };
        auto const with = [](json::Value params, json::StaticString const& name) {
            params[name] = "text";
            return params;
        };
        auto const loginUrl = std::format("http://user:text@127.0.0.1:{}/", webhook.port());

        struct Case
        {
            std::string_view label;
            json::Value params;
            std::string_view refusal;  ///< What `subscribe` shows at version 3.
        };
        std::vector<Case> const cases{
            {
                .label = "username",
                .params = with(urlParams(webhook.url()), jss::username),
                .refusal = "invalidParams: Field 'username' is not supported. Use 'url_username'.",
            },
            {
                .label = "password",
                .params = with(urlParams(webhook.url()), jss::password),
                .refusal = "invalidParams: Field 'password' is not supported. Use 'url_password'.",
            },
            {
                .label = "a login inside the url",
                .params = urlParams(loginUrl),
                .refusal = "invalidParams: Field 'url' has a login. Use 'url_username' and "
                           "'url_password'.",
            },
            // A `url` with an `@` in its authority and no user is refused too.
            {
                .label = "an empty login inside the url",
                .params = urlParams(std::format("http://@127.0.0.1:{}/", webhook.port())),
                .refusal = "invalidParams: Field 'url' has a login. Use 'url_username' and "
                           "'url_password'.",
            },
        };
        for (auto const& c : cases)
        {
            auto const refused = send("subscribe", c.params, kSpecVersion);
            BEAST_EXPECTS(refused.status == kBadRequest, c.label);
            BEAST_EXPECTS(outcomeOf(refused.json) == c.refusal, refused.body);

            // The refusal made no subscriber and fixed no version, so version 2 serves the same
            // request.
            auto const served = send("subscribe", c.params, 2u);
            BEAST_EXPECTS(outcomeOf(served.json) == "success", served.body);

            // `unsubscribe` at version 3 removes the subscriber of that `url`, so the `url`
            // accepts another version.
            auto const removed = send("unsubscribe", c.params, kSpecVersion);
            BEAST_EXPECTS(outcomeOf(removed.json) == "success", removed.body);
            auto const again = send("subscribe", c.params, 1u);
            BEAST_EXPECTS(outcomeOf(again.json) == "success", again.body);
            auto const cleared = send("unsubscribe", c.params, 1u);
            BEAST_EXPECTS(outcomeOf(cleared.json) == "success", cleared.body);
        }

        // Version 3 serves a login in the two fields.
        auto const login =
            with(with(urlParams(webhook.url()), jss::url_username), jss::url_password);
        auto const served = send("subscribe", login, kSpecVersion);
        BEAST_EXPECTS(outcomeOf(served.json) == "success", served.body);
        auto const removed = send("unsubscribe", login, kSpecVersion);
        BEAST_EXPECTS(outcomeOf(removed.json) == "success", removed.body);

        // The role of the request is checked before its login. An old name that is not about
        // the `url` is checked before the role.
        Env guarded{*this, withAdminCredentials(envconfig())};
        auto const noRole = post(guarded, requestAt("subscribe", cases[0].params, kSpecVersion));
        BEAST_EXPECTS(noRole.status == boost::beast::http::status::forbidden, noRole.body);
        BEAST_EXPECTS(
            outcomeOf(noRole.json) == "noPermission: You don't have permission for this command.",
            noRole.body);

        json::Value oldName = urlParams(webhook.url());
        oldName[jss::rt_accounts][0u] = guarded.master.human();
        auto const named = post(guarded, requestAt("subscribe", oldName, kSpecVersion));
        BEAST_EXPECTS(
            outcomeOf(named.json) ==
                "invalidParams: Field 'rt_accounts' is not supported. Use 'accounts_proposed'.",
            named.body);
    }

    void
    testTheLedgerFieldIsRefused()
    {
        testcase("API version 3 refuses the ledger field of a request that selects a ledger");

        using namespace jtx;
        Env env{*this};
        auto const account = env.master.human();
        constexpr std::string_view kRefusal =
            "invalidParams: Field 'ledger' is not supported. Use 'ledger_index' or "
            "'ledger_hash'.";

        // Each command, with the parameters that it needs beside the ledger.
        auto const accountOnly = [&account] {
            json::Value params(json::ValueType::Object);
            params[jss::account] = account;
            return params;
        }();
        auto const entry = [&account] {
            json::Value params(json::ValueType::Object);
            params[jss::account_root] = account;
            return params;
        }();
        auto const path = [&account] {
            json::Value params(json::ValueType::Object);
            params[jss::source_account] = account;
            params[jss::destination_account] = account;
            params[jss::destination_amount] = "1000000";
            return params;
        }();
        std::vector<std::pair<std::string_view, json::Value>> const commands{
            {"account_info", accountOnly},
            {"account_objects", accountOnly},
            {"ledger", json::Value{json::ValueType::Object}},
            {"ledger_entry", entry},
            {"ripple_path_find", path},
        };
        for (auto const& [method, base] : commands)
        {
            json::Value old = base;
            old[jss::ledger] = "current";
            json::Value renamed = base;
            renamed[jss::ledger_index] = "current";

            auto const refused = post(env, requestAt(method, old, kSpecVersion));
            BEAST_EXPECTS(refused.status == kBadRequest, method);
            BEAST_EXPECTS(outcomeOf(refused.json) == kRefusal, refused.body);

            // The refusal comes before the check of the number of selectors.
            json::Value both = old;
            both[jss::ledger_index] = "current";
            auto const two = post(env, requestAt(method, both, kSpecVersion));
            BEAST_EXPECTS(outcomeOf(two.json) == kRefusal, two.body);

            auto const served = post(env, requestAt(method, renamed, kSpecVersion));
            BEAST_EXPECTS(outcomeOf(served.json) == "success", served.body);

            // Versions 1 and 2 serve the field.
            for (auto const apiVersion : {1u, 2u})
            {
                auto const legacy = post(env, requestAt(method, old, apiVersion));
                BEAST_EXPECTS(outcomeOf(legacy.json) == "success", legacy.body);
            }
        }

        // A WebSocket request gets the same refusal.
        json::Value frame = wsFrame("account_info", kSpecVersion);
        frame[jss::account] = account;
        frame[jss::ledger] = "current";
        BEAST_EXPECT(outcomeOf(exchangeWS(*this, env, frame)) == kRefusal);
    }

public:
    void
    run() override
    {
        testTopLevelVersion();
        testMethodBatchIsServedBelowVersion3();
        testBatchIsNoMethodAtVersion3();
        testSpecSuccessEnvelope();
        testSpecErrorEnvelope();
        testSpecStatusOfNoPermission();
        testSpecHandlerException();
        testSpecNotices();
        testSpecLoadNotice();
        testSpecRejectsALoneRequest();
        testSpecRejectsAnUnusableId();
        testSpecCheckOrder();
        testWSSpecEnvelope();
        testSpecMethodRejectionsOnBothTransports();
        testWSSpecRejections();
        testWSSpecLoadNotice();
        testSpecRejectsInsideABatch();
        testSpecBatchOverload();
        testArrayBatchAnswersEachEntry();
        testArrayBatchWithoutVersion3();
        testOldSubscriptionNamesAreRefused();
        testALoginOutsideTheUrlFieldsIsRefused();
        testTheLedgerFieldIsRefused();
    }
};

BEAST_DEFINE_TESTSUITE(ApiVersion3, rpc, xrpl);

}  // namespace xrpl::test
