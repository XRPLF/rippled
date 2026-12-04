#pragma once

#include <xrpld/core/Config.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_value.h>

#include <boost/asio/io_context.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xrpl {

// This a trusted interface, the user is expected to provide valid input to
// perform valid requests. Error catching and reporting is not a requirement of
// the command line interface.
//
// Improvements to be more strict and to provide better diagnostics are welcome.

/**
 * Processes XRPL RPC calls.
 */
namespace rpc_call {

/**
 * Runs one command line command and prints the output.
 *
 * A key that the server generated is printed. A secret of the request is
 * printed masked.
 *
 * @param config The client configuration naming the server and credentials.
 * @param vCmd The method name followed by its arguments.
 * @param logs The log manager.
 * @return The exit code.
 */
int
fromCommandLine(Config const& config, std::vector<std::string> const& vCmd, Logs& logs);

/**
 * Posts a JSON-RPC request over HTTP and hands the reply to a callback.
 *
 * @param ioContext The context that runs the request.
 * @param strIp The address of the server.
 * @param iPort The port of the server.
 * @param strUsername The user name of the HTTP basic authentication.
 * @param strPassword The password of the HTTP basic authentication.
 * @param strPath The path of the request.
 * @param strMethod The method to call.
 * @param jvParams The parameters of the call.
 * @param bSSL Whether the connection is secure.
 * @param quiet Whether the connection is made without a log line.
 * @param logs The log manager.
 * @param callbackFuncP Receives the parsed reply, with each secret marked
 *        by name. Empty when the reply is not needed.
 * @param headers Extra HTTP headers to send.
 * @param policy Selects which secrets of @p jvParams the request reveals. A
 *        client that sends its own secrets passes
 *        json::SecretPolicy::RevealAll.
 * @param apiVersion The API version that the request names at its top level,
 *        beside `method`, if any.
 */
void
fromNetwork(
    boost::asio::io_context& ioContext,
    std::string const& strIp,
    std::uint16_t const iPort,
    std::string const& strUsername,
    std::string const& strPassword,
    std::string const& strPath,
    std::string const& strMethod,
    json::Value const& jvParams,
    bool const bSSL,
    bool quiet,
    Logs& logs,
    std::function<void(json::Value const& jvInput)> callbackFuncP =
        std::function<void(json::Value const& jvInput)>(),
    std::unordered_map<std::string, std::string> headers = {},
    json::SecretPolicy policy = json::SecretPolicy::Mask,
    std::optional<unsigned> apiVersion = std::nullopt);
}  // namespace rpc_call

/**
 * Translates command line arguments into the request the client sends.
 *
 * @param args The method name followed by its positional arguments.
 * @param retParams Receives the arguments as `method` and `params`, the form
 *         `rpc` echoes on an error.
 * @param apiVersion The `api_version` stamped on each request naming none.
 * @param j The journal the built request is logged to, masked.
 * @return The request, an array of requests, or the parser's error object.
 *         Its secrets have the origin json::SecretOrigin::Request, so only a
 *         writer with json::SecretPolicy::RevealAll reveals them.
 */
json::Value
rpcCmdToJson(
    std::vector<std::string> const& args,
    json::Value& retParams,
    unsigned int apiVersion,
    beast::Journal j);

/**
 * Return the names of all methods accepted on the command line.
 *
 * The names view refers to storage that outlives the program, so it is safe to
 * hold on to.
 */
std::span<std::string_view const>
commandLineMethodNames();

/**
 * Runs one command line command against the configured server. The xrpld
 * command line and the unit tests call it.
 *
 * On an error the output also has `request_sent` (the request, with its
 * secrets marked) and `rpc` (the arguments as typed, with the mask in place
 * of each argument that is a secret of the request and of each secret field
 * of an argument that is JSON text). When the parser refuses the command
 * line, `rpc` has the mask in place of each argument.
 *
 * A request that names an `api_version` of rpc::kApiMinimumSpecVersion or
 * above is sent with that member at the top level of the body, beside
 * `method`, and not in `params`. A lower version is sent in `params`.
 *
 * A `json2` batch in which each request names such a version is sent as an
 * array, which is the batch of JSON-RPC 2.0: each entry has its `api_version`
 * at its top level and its arguments in `params`. Each other `json2` batch is
 * sent as a `method: "batch"` body.
 *
 * @param args The method name followed by its arguments.
 * @param config The client configuration naming the server and credentials.
 * @param logs The log manager.
 * @param apiVersion The `api_version` to request.
 * @param headers Extra HTTP headers to send.
 * @return The exit code and the output to print.
 */
std::pair<int, json::Value>
rpcClient(
    std::vector<std::string> const& args,
    Config const& config,
    Logs& logs,
    unsigned int apiVersion,
    std::unordered_map<std::string, std::string> const& headers = {});

}  // namespace xrpl
