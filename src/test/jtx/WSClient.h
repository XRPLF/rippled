#pragma once

#include <test/jtx/AbstractClient.h>

#include <xrpld/core/Config.h>

#include <xrpl/json/json_value.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace xrpl::test {

class WSClient : public AbstractClient
{
public:
    /**
     * Retrieve a message.
     */
    virtual std::optional<json::Value>
    getMsg(std::chrono::milliseconds const& timeout = std::chrono::milliseconds{0}) = 0;

    /**
     * Retrieve a message that meets the predicate criteria.
     */
    virtual std::optional<json::Value>
    findMsg(
        std::chrono::milliseconds const& timeout,
        std::function<bool(json::Value const&)> pred) = 0;

    /**
     * Sends a command and returns its reply as it arrived.
     *
     * `invoke` gives each reply the legacy envelope. A test of the envelope
     * needs the reply of the server.
     *
     * @param cmd The method to call.
     * @param params The parameters to send with it.
     * @return The reply, or nullopt if none arrived.
     */
    virtual std::optional<json::Value>
    invokeRaw(std::string const& cmd, json::Value const& params) = 0;
};

/**
 * Returns a client operating through WebSockets/S.
 *
 * @param cfg The server configuration to read the port from.
 * @param v2 Whether to connect to the `ws2` port, in place of `ws`.
 * @param rpcVersion With 2, a request has `jsonrpc`, `ripplerpc`, `id` and
 *        `method`. With each other value it has `command`.
 * @param headers Extra headers to send with the upgrade request.
 * @param apiVersion The `api_version` of each request, when given. From
 *        version 3 it selects the JSON-RPC 2.0 envelope.
 * @return The client.
 */
std::unique_ptr<WSClient>
makeWSClient(
    Config const& cfg,
    bool v2 = true,
    unsigned rpcVersion = 2,
    std::unordered_map<std::string, std::string> const& headers = {},
    std::optional<unsigned> apiVersion = std::nullopt);

}  // namespace xrpl::test
