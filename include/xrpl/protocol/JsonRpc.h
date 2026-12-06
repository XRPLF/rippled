#pragma once

#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>

namespace xrpl::rpc {

// Constants of the JSON-RPC 2.0 protocol itself.
//
// Kept apart from the `api_version` and `ripplerpc` constants in ApiVersion.h,
// which go when support for API versions 1 and 2 goes.

/**
 * Value of the `jsonrpc` member of a request and of its reply, fixed at "2.0"
 * by the JSON-RPC specification. A json::Value that is made from it holds the
 * pointer and makes no copy.
 */
inline constexpr json::StaticString kJsonRpcVersion{"2.0"};

/**
 * Codes for the `code` member of a JSON-RPC error object.
 *
 * The specification reserves -32768 to -32000 and leaves -32000 to -32099 to
 * the implementation. The codes from kJsonRpcServerOverloaded on are in the
 * reserved range. Clients match on them.
 *
 * kJsonRpcServerError is the code for an error that a handler reports. The
 * XRPL token and code are in the `data` member of the error.
 */
/** @{ */
inline constexpr json::Int kJsonRpcServerError{-32000};
inline constexpr json::Int kJsonRpcInvalidRequest{-32600};
inline constexpr json::Int kJsonRpcMethodNotFound{-32601};
inline constexpr json::Int kJsonRpcInvalidParams{-32602};
inline constexpr json::Int kJsonRpcServerOverloaded{-32604};
inline constexpr json::Int kJsonRpcForbidden{-32605};
inline constexpr json::Int kJsonRpcWrongVersion{-32606};
/** @} */

/**
 * Fixed texts for the `message` member of a JSON-RPC error object. A
 * json::Value that is made from a static string holds the pointer and makes
 * no copy.
 *
 * From API version 3 a reply with the code of one of these texts has the text
 * in `message` and the reason of the server in `data`.
 */
/** @{ */
inline constexpr json::StaticString kJsonRpcInvalidRequestMessage{"Invalid Request"};
inline constexpr json::StaticString kJsonRpcMethodNotFoundMessage{"Method not found"};
inline constexpr json::StaticString kJsonRpcInvalidParamsMessage{"Invalid params"};
/** @} */

}  // namespace xrpl::rpc
