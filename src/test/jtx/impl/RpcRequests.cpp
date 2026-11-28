#include <test/jtx/RpcRequests.h>

#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcReply.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>

#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/JsonRpc.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/ResourceManager.h>
#include <xrpl/resource/detail/Tuning.h>

#include <boost/beast/http/fields.hpp>

#include <cstddef>
#include <format>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::test {

jtx::Env
capturingEnv(
    beast::unit_test::Suite& suite,
    std::string& logs,
    beast::Severity threshold,
    std::unique_ptr<Config> config)
{
    return jtx::Env{suite, std::move(config), std::make_unique<CaptureLogs>(&logs), threshold};
}

resource::Consumer
chargeEndpoint(jtx::Env& env, int balance)
{
    auto usage = env.app().getResourceManager().newInboundEndpoint(
        beast::ip::Endpoint::fromString(getEnvLocalhostAddr()));
    usage.charge(resource::Charge{balance * resource::kDecayWindowSeconds, "test load"});
    return usage;
}

resource::Consumer
overloadEndpoint(jtx::Env& env)
{
    return chargeEndpoint(env, 2 * resource::kDropThreshold);
}

HttpReply
postText(jtx::Env& env, std::string const& body, boost::beast::http::fields const& fields)
{
    auto raw = rawPost(env, body, fields);
    HttpReply reply{.status = raw.status, .body = std::move(raw.body), .json = {}};
    if (!json::Reader{}.parse(reply.body, reply.json))
        reply.json = json::Value{};
    return reply;
}

HttpReply
post(jtx::Env& env, json::Value const& request, boost::beast::http::fields const& fields)
{
    return postText(env, to_string(request), fields);
}

json::Value
makeRequest(std::string_view method, json::Value params)
{
    json::Value request;
    request[jss::method] = std::string{method};
    request[jss::params] = json::ValueType::Array;
    request[jss::params].append(std::move(params));
    return request;
}

HttpReply
postAtRippleRpc(
    jtx::Env& env,
    std::string_view method,
    json::Value const& ripplerpc,
    json::Value params)
{
    params[jss::ripplerpc] = ripplerpc;
    return post(env, makeRequest(method, std::move(params)));
}

json::Value
makeBatch(std::vector<json::Value> const& entries)
{
    json::Value batch;
    batch[jss::method] = "batch";
    batch[jss::params] = json::ValueType::Array;
    for (auto const& entry : entries)
        batch[jss::params].append(entry);
    return batch;
}

json::Value
makeArray(std::vector<json::Value> const& entries)
{
    json::Value array{json::ValueType::Array};
    for (auto const& entry : entries)
        array.append(entry);
    return array;
}

json::Value const&
expectEntries(
    beast::unit_test::Suite& suite,
    HttpReply const& posted,
    std::size_t size,
    std::string_view label,
    std::source_location const location)
{
    static json::Value const kNone{json::ValueType::Array};

    auto const served = posted.status == kOk && posted.json.isArray() && posted.json.size() == size;
    suite.expect(
        served,
        std::format("{}: expected status 200 and {} entries, got {}", label, size, posted.body),
        location.file_name(),
        static_cast<int>(location.line()));
    return served ? posted.json : kNone;
}

void
expectLegacyEntryError(
    beast::unit_test::Suite& suite,
    json::Value const& entry,
    json::Int code,
    std::string_view message,
    std::string_view label,
    std::source_location const location)
{
    auto const& error = memberOf(errorObject(entry), jss::error);
    suite.expect(
        memberOf(error, jss::code) == code && memberOf(error, jss::message) == std::string{message},
        std::format(
            "{}: expected the error {} '{}', got {}", label, code, message, to_string(entry)),
        location.file_name(),
        static_cast<int>(location.line()));
}

void
expectSpecError(
    beast::unit_test::Suite& suite,
    json::Value const& reply,
    json::Int code,
    std::string_view reason,
    std::string_view label,
    std::source_location const location)
{
    auto const text = std::format(
        "{}: expected the error {} '{}', got {}", label, code, reason, to_string(reply));
    auto const check = [&](bool condition) {
        return suite.expect(
            condition, text, location.file_name(), static_cast<int>(location.line()));
    };
    if (!check(reply.isObject()))
        return;

    auto const& error = errorObject(reply);
    check(reply[jss::jsonrpc] == rpc::kJsonRpcVersion && reply.isMember(jss::id));
    check(reply.size() == 3);
    check(memberOf(error, jss::code) == code);
    if (code == rpc::kJsonRpcInvalidRequest || code == rpc::kJsonRpcInvalidParams)
    {
        check(
            memberOf(error, jss::message) ==
            (code == rpc::kJsonRpcInvalidRequest ? rpc::kJsonRpcInvalidRequestMessage
                                                 : rpc::kJsonRpcInvalidParamsMessage));
        check(memberOf(error, jss::data) == std::string{reason});
    }
    else
    {
        check(memberOf(error, jss::message) == std::string{reason});
        check(!error.isMember(jss::data));
    }
}

json::Value
exchangeWS(
    beast::unit_test::Suite& suite,
    RawWebSocket& ws,
    std::string_view text,
    std::source_location const location)
{
    auto const received = ws.exchange(text);
    json::Value reply;
    suite.expect(
        received && json::Reader{}.parse(*received, reply),
        "The WebSocket request has no reply, or the reply is not JSON",
        location.file_name(),
        static_cast<int>(location.line()));
    return reply;
}

json::Value
exchangeWS(
    beast::unit_test::Suite& suite,
    jtx::Env& env,
    json::Value const& frame,
    std::source_location const location)
{
    RawWebSocket ws{env};
    return exchangeWS(suite, ws, to_string(frame), location);
}

json::Value
exchangeWSAsRpc(
    beast::unit_test::Suite& suite,
    jtx::Env& env,
    json::Value const& frame,
    std::source_location const location)
{
    json::Value reply = exchangeWS(suite, env, frame, location);
    suite.expect(
        memberOf(reply, jss::type) == jss::response,
        std::format("The type of the reply is not response: {}", to_string(reply)),
        location.file_name(),
        static_cast<int>(location.line()));
    if (reply.isObject())
        reply.removeMember(jss::type);
    return reply;
}

}  // namespace xrpl::test
