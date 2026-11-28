#include <xrpld/rpc/RPCHandler.h>

#include <xrpld/app/ledger/LedgerMaster.h>  // IWYU pragma: keep
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/Handler.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/Log.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/json/Secret.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>  // IWYU pragma: keep
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>

#include <rpcspec/Errors.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>

namespace xrpl::rpc {

namespace {

/**
 * This code is called from both the HTTP RPC handler and Websockets.
 *
 * The form of the Json returned is somewhat different between the two services.
 * The shapes below are those of API versions 1 and 2. From API version 3 the
 * two transports answer with the JSON-RPC 2.0 envelope, and a WebSocket reply
 * also has `type`.
 *
 * HTML:
 *   Success:
 *      {
 *         "result" : {
 *            "ledger" : {
 *               "accepted" : false,
 *               "transaction_hash" : "..."
 *            },
 *            "ledger_index" : 10300865,
 *            "validated" : false,
 *            "status" : "success"  # Status is inside the result.
 *         }
 *      }
 *
 *   Failure:
 *      {
 *         "result" : {
 *            // api_version == 1
 *            "error" : "noNetwork",
 *            "error_code" : 17,
 *            "error_message" : "Not synced to the network.",
 *
 *            // api_version == 2
 *            "error" : "notSynced",
 *            "error_code" : 18,
 *            "error_message" : "Not synced to the network.",
 *
 *            "request" : {
 *               "command" : "ledger",
 *               "ledger_index" : 10300865
 *            },
 *            "status" : "error"
 *         }
 *      }
 *
 * Websocket:
 *   Success:
 *      {
 *         "result" : {
 *            "ledger" : {
 *               "accepted" : false,
 *               "transaction_hash" : "..."
 *            },
 *            "ledger_index" : 10300865,
 *            "validated" : false
 *         }
 *         "type": "response",
 *         "status": "success",   # Status is OUTside the result!
 *         "id": "client's ID",   # Optional
 *         "warning": 3.14        # Optional
 *      }
 *
 *   Failure:
 *      {
 *        // api_version == 1
 *        "error" : "noNetwork",
 *        "error_code" : 17,
 *        "error_message" : "Not synced to the network.",
 *
 *        // api_version == 2
 *        "error" : "notSynced",
 *        "error_code" : 18,
 *        "error_message" : "Not synced to the network.",
 *
 *        "request" : {
 *           "command" : "ledger",
 *           "ledger_index" : 10300865
 *        },
 *        "type": "response",
 *        "status" : "error",
 *        "id": "client's ID"   # Optional
 *      }
 */

/**
 * Finds the handler for the command that a request names.
 *
 * The request names its command in `command`, in `method`, or in both when
 * the two agree. Only a string names a command. A member of another type
 * names no command, as a string that no handler has. From
 * kApiMinimumSpecVersion a member that is null is an absent member.
 *
 * @param context The request, its role and the server it runs on.
 * @param result Receives the handler when the request is accepted. It does
 *        not change otherwise.
 * @return `RpcSuccess` when @p result names the handler to run. Otherwise
 *         the reason that the request is rejected: `RpcTooBusy`,
 *         `RpcCommandMissing` (the request is not an object, or it has
 *         neither member), `RpcUnknownCommand`, `RpcNoPermission`, or the
 *         condition of the handler that the server does not meet.
 */
ErrorCodeI
fillHandler(JsonContext& context, Handler const*& result)
{
    if (!isUnlimited(context.role))
    {
        // Count all jobs at jtCLIENT priority or higher.
        int const jobCount = context.app.getJobQueue().getJobCountGE(JtClient);
        if (jobCount > tuning::kMaxJobQueueClients)
        {
            JLOG(context.j.debug()) << "Too busy for command: " << jobCount;
            return RpcTooBusy;
        }
    }

    json::Value const& params = context.params;
    if (!params.isObject())
        return RpcCommandMissing;

    // The const `operator[]` gives null for an absent member.
    json::Value const& command = params[jss::command];
    json::Value const& method = params[jss::method];
    bool const nullIsAbsent = isSpecVersion(context.apiVersion);
    bool const hasCommand = nullIsAbsent ? !command.isNull() : params.isMember(jss::command);
    bool const hasMethod = nullIsAbsent ? !method.isNull() : params.isMember(jss::method);

    if (!hasCommand && !hasMethod)
        return RpcCommandMissing;

    // Only a string names a command.
    if ((hasCommand && !command.isString()) || (hasMethod && !method.isString()))
        return RpcUnknownCommand;
    if (hasCommand && hasMethod && command != method)
        return RpcUnknownCommand;

    std::string const strCommand = (hasCommand ? command : method).asString();

    JLOG(context.j.trace()) << "COMMAND:" << loggableCommandName(strCommand);
    JLOG(context.j.trace()) << "REQUEST:" << context.params;
    auto handler = getHandler(context.apiVersion, context.app.config().betaRpcApi, strCommand);

    if (handler == nullptr)
        return RpcUnknownCommand;

    if (handler->role == Role::ADMIN && context.role != Role::ADMIN)
        return RpcNoPermission;

    ErrorCodeI const res = conditionMet(handler->condition, context);
    if (res != RpcSuccess)
    {
        return res;
    }

    result = handler;
    return RpcSuccess;
}

::rpc::Status
callMethod(JsonContext& context, Handler::Method method, std::string_view name, json::Value& result)
{
    static std::atomic<std::uint64_t> kRequestId{0};
    auto& perfLog = context.app.getPerfLog();
    std::uint64_t const curId = ++kRequestId;
    try
    {
        perfLog.rpcStart(name, curId);
        auto const v =
            context.app.getJobQueue().makeLoadEvent(JtGeneric, std::string{"cmd:"}.append(name));

        auto const start = std::chrono::system_clock::now();
        auto ret = method(context, result);
        auto const end = std::chrono::system_clock::now();

        JLOG(context.j.debug()) << "RPC call " << name << " completed in "
                                << ((end - start).count() / 1000000000.0) << "seconds";
        perfLog.rpcFinish(name, curId);
        return ret;
    }
    catch (std::exception& e)
    {
        perfLog.rpcError(name, curId);
        JLOG(context.j.info()) << "Caught throw: " << e.what();

        if (context.loadType == resource::kFeeReferenceRpc)
            context.loadType = resource::kFeeExceptionRpc;

        injectError(RpcInternal, result);
        return RpcInternal;
    }
}

}  // namespace

std::string
loggableCommandName(std::string_view name)
{
    // The most bytes of a command name that a log line carries.
    static constexpr std::size_t kMaxLoggedCommandChars = 32;

    return to_string(json::Value{std::string{name.substr(0, kMaxLoggedCommandChars)}});
}

::rpc::Status
doCommand(rpc::JsonContext& context, json::Value& result)
{
    // Each entry point marks the secrets of the request where it parses it. The log lines and
    // the request echo rely on that.
    XRPL_ASSERT(
        json::secretMembersHaveOrigin(context.params, json::SecretOrigin::Request),
        "xrpl::rpc::doCommand : secrets of the request are marked");

    Handler const* handler = nullptr;
    if (auto const error = fillHandler(context, handler))
    {
        injectError(error, result);
        return error;
    }

    // No null check on the method: Handler::Method has no default constructor, so
    // every entry in the dispatch table names one.
    if (!context.headers.user.empty() || !context.headers.forwardedFor.empty())
    {
        JLOG(context.j.debug()) << "start command: " << handler->name
                                << ", user: " << context.headers.user
                                << ", forwarded for: " << context.headers.forwardedFor;

        auto const ret = callMethod(context, handler->valueMethod, handler->name, result);

        JLOG(context.j.debug()) << "finish command: " << handler->name
                                << ", user: " << context.headers.user
                                << ", forwarded for: " << context.headers.forwardedFor;

        return ret;
    }

    return callMethod(context, handler->valueMethod, handler->name, result);
}

Role
roleRequired(unsigned int version, bool betaEnabled, std::string_view method)
{
    auto handler = rpc::getHandler(version, betaEnabled, method);

    if (handler == nullptr)
        return Role::FORBID;

    return handler->role;
}

}  // namespace xrpl::rpc
