#pragma once

#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/resource/Consumer.h>

#include <boost/beast/http/fields.hpp>
#include <boost/beast/http/status.hpp>

#include <cstddef>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace xrpl::test {

/**
 * The HTTP status of a reply that the server served.
 */
inline constexpr auto kOk = boost::beast::http::status::ok;

/**
 * The HTTP status of a reply to a request that the server refused to read.
 */
inline constexpr auto kBadRequest = boost::beast::http::status::bad_request;

/**
 * A seed that a test puts where a secret goes, and then expects in no
 * output. It is the seed of kPassphrase.
 */
inline constexpr auto kSensitiveSeed = "snoPBrXtMeMyMHUVTgbuqAfg1SUTb";

/**
 * The passphrase whose seed is kSensitiveSeed.
 */
inline constexpr auto kPassphrase = "masterpassphrase";

/**
 * Builds an environment whose log is captured.
 *
 * @param suite The suite that owns the environment.
 * @param logs Receives the log when the environment ends.
 * @param threshold The lowest severity that is captured.
 * @param config The configuration of the server.
 * @return The environment.
 */
[[nodiscard]] jtx::Env
capturingEnv(
    beast::unit_test::Suite& suite,
    std::string& logs,
    beast::Severity threshold,
    std::unique_ptr<Config> config = jtx::envconfig());

/**
 * Charges the inbound resource entry of the local address to a balance.
 *
 * The balance sums charges over the decay window, so one large charge
 * stands in for thousands of requests.
 *
 * @param env The environment whose resource manager holds the entry.
 * @param balance The balance that the entry gets.
 * @return The consumer, which keeps the entry while it exists.
 */
[[nodiscard]] resource::Consumer
chargeEndpoint(jtx::Env& env, int balance);

/**
 * Charges the inbound resource entry of the local address past the drop
 * threshold.
 *
 * @param env The environment whose resource manager holds the entry.
 * @return The consumer, which keeps the entry while it exists.
 */
[[nodiscard]] resource::Consumer
overloadEndpoint(jtx::Env& env);

/**
 * One HTTP reply: its status, its body and the body parsed as JSON.
 */
struct HttpReply
{
    boost::beast::http::status status{};
    std::string body;
    json::Value json;
};

/**
 * Posts @p body to the RPC port of @p env on a new connection.
 *
 * @param env The environment that names the port.
 * @param body The text to post, as it is.
 * @param fields Extra headers to send.
 * @return The reply. `json` is null when the body is not JSON.
 */
[[nodiscard]] HttpReply
postText(jtx::Env& env, std::string const& body, boost::beast::http::fields const& fields = {});

/**
 * Posts @p request to the RPC port of @p env on a new connection.
 *
 * @param env The environment that names the port.
 * @param request The request to post.
 * @param fields Extra headers to send.
 * @return The reply. `json` is null when the body is not JSON.
 */
[[nodiscard]] HttpReply
post(jtx::Env& env, json::Value const& request, boost::beast::http::fields const& fields = {});

/**
 * Builds a request with its parameters in a one-element array.
 *
 * @param method The method that the request names.
 * @param params The parameter object.
 * @return The request.
 */
[[nodiscard]] json::Value
makeRequest(std::string_view method, json::Value params = json::ValueType::Object);

/**
 * Posts a request that names a `ripplerpc` version, which selects the reply
 * envelope.
 *
 * @param env The environment that names the port.
 * @param method The method that the request names.
 * @param ripplerpc The value of `ripplerpc`.
 * @param params The parameter object.
 * @return The reply. `json` is null when the body is not JSON.
 */
[[nodiscard]] HttpReply
postAtRippleRpc(
    jtx::Env& env,
    std::string_view method,
    json::Value const& ripplerpc,
    json::Value params = json::ValueType::Object);

/**
 * Builds a `method: "batch"` body.
 *
 * @param entries The entries, in order.
 * @return The body.
 */
[[nodiscard]] json::Value
makeBatch(std::vector<json::Value> const& entries);

/**
 * Builds a body that is an array, the batch form of JSON-RPC 2.0.
 *
 * @param entries The entries, in order.
 * @return The body.
 */
[[nodiscard]] json::Value
makeArray(std::vector<json::Value> const& entries);

/**
 * Checks that a reply has status 200 and is an array of @p size entries.
 *
 * @param suite The suite that records each check.
 * @param posted The reply to a batch.
 * @param size The number of entries expected.
 * @param label Names the case in a failure.
 * @param location The caller, which a failed check reports.
 * @return The array, or an empty array when a check fails, so that a loop
 *         over the result reads no entry that is absent.
 */
json::Value const&
expectEntries(
    beast::unit_test::Suite& suite,
    HttpReply const& posted,
    std::size_t size,
    std::string_view label = {},
    std::source_location location = std::source_location::current());

/**
 * Refuses a reply that ends with the statement, because the result refers
 * to the reply.
 */
json::Value const&
expectEntries(
    beast::unit_test::Suite&,
    HttpReply const&&,
    std::size_t,
    std::string_view = {},
    std::source_location = std::source_location::current()) = delete;

/**
 * Checks that an entry of a `method: "batch"` reply is the error object of a
 * request that is rejected before it reaches a handler.
 *
 * @param suite The suite that records the check.
 * @param entry One element of the reply.
 * @param code The `error.error.code` expected.
 * @param message The `error.error.message` expected.
 * @param label Names the case in a failure.
 * @param location The caller, which a failed check reports.
 */
void
expectLegacyEntryError(
    beast::unit_test::Suite& suite,
    json::Value const& entry,
    json::Int code,
    std::string_view message,
    std::string_view label = {},
    std::source_location location = std::source_location::current());

/**
 * The reply at API version 3 to a request with an `id` that the JSON-RPC 2.0
 * specification does not allow.
 */
inline constexpr std::string_view kUnusableIdReply =
    R"({"error":{"code":-32600,"data":"id is not a string, a number or null",)"
    R"("message":"Invalid Request"},"id":null,"jsonrpc":"2.0"})";

/**
 * Checks that a reply is the JSON-RPC 2.0 error object of a request that is
 * rejected before it reaches a handler, with no member of the request but
 * `id`.
 *
 * For the two codes with a fixed message, `message` is that text and `data`
 * is @p reason. For each other code, `message` is @p reason and the error
 * has no `data`.
 *
 * @param suite The suite that records the check.
 * @param reply One reply, or one element of a batch reply.
 * @param code The `error.code` expected.
 * @param reason The reason expected.
 * @param label Names the case in a failure.
 * @param location The caller, which a failed check reports.
 */
void
expectSpecError(
    beast::unit_test::Suite& suite,
    json::Value const& reply,
    json::Int code,
    std::string_view reason,
    std::string_view label = {},
    std::source_location location = std::source_location::current());

/**
 * Sends @p text on an open WebSocket connection and returns the reply.
 *
 * @param suite The suite that records the check.
 * @param ws The connection.
 * @param text The frame to send, as it is. It need not be JSON.
 * @param location The caller, which a failed check reports.
 * @return The reply, or null when there is none or it is not JSON, which
 *         is reported as a failure.
 */
json::Value
exchangeWS(
    beast::unit_test::Suite& suite,
    RawWebSocket& ws,
    std::string_view text,
    std::source_location location = std::source_location::current());

/**
 * Sends @p frame on a new WebSocket connection and returns the reply.
 *
 * @param suite The suite that records the check.
 * @param env The environment that names the port.
 * @param frame The request to send.
 * @param location The caller, which a failed check reports.
 * @return The reply, or null when there is none or it is not JSON, which
 *         is reported as a failure.
 */
json::Value
exchangeWS(
    beast::unit_test::Suite& suite,
    jtx::Env& env,
    json::Value const& frame,
    std::source_location location = std::source_location::current());

/**
 * Sends @p frame on a new WebSocket connection and returns the reply in the
 * form of a JSON-RPC (HTTP) reply, which has no `type`.
 *
 * @param suite The suite that records each check.
 * @param env The environment that names the port.
 * @param frame The request to send.
 * @param location The caller, which a failed check reports.
 * @return The reply without its `type`. A reply whose `type` is not
 *         `response` is reported as a failure.
 */
json::Value
exchangeWSAsRpc(
    beast::unit_test::Suite& suite,
    jtx::Env& env,
    json::Value const& frame,
    std::source_location location = std::source_location::current());

}  // namespace xrpl::test
