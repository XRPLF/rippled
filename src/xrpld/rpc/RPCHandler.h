#pragma once

#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>

#include <xrpl/json/json_value.h>

#include <rpcspec/Errors.hpp>

#include <string>
#include <string_view>

namespace xrpl::rpc {

struct JsonContext;

/**
 * Runs the command that a request names and stores its reply.
 *
 * It asserts that each secret member of the request has the origin
 * json::SecretOrigin::Request.
 *
 * @param context The context of the request, with its parameters.
 * @param result Receives the reply of the handler, or the error.
 * @return The status of the command.
 */
::rpc::Status
doCommand(rpc::JsonContext& context, json::Value& result);

/**
 * Renders a command name that a client sent for a log line.
 *
 * The name is cut to 32 bytes and written as a quoted JSON string, so a
 * control character in it is escaped. The cut is by bytes, so a multi-byte
 * character can be split.
 *
 * @param name The command name.
 * @return The cut, quoted name.
 */
[[nodiscard]] std::string
loggableCommandName(std::string_view name);

Role
roleRequired(unsigned int version, bool betaEnabled, std::string_view method);

}  // namespace xrpl::rpc
