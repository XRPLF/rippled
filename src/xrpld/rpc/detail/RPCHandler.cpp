#include <xrpld/rpc/RPCHandler.h>

#include <xrpld/app/ledger/LedgerMaster.h>  // IWYU pragma: keep
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/Handler.h>
#include <xrpld/rpc/detail/RpcSpanNames.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/Log.h>
#include <xrpl/core/Job.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/PerfLog.h>
#include <xrpl/json/to_string.h>  // IWYU pragma: keep
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/telemetry/SpanGuard.h>

#include <rpcspec/Errors.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <variant>

namespace xrpl {
using namespace telemetry;
namespace rpc {

namespace {

/**
 * This code is called from both the HTTP RPC handler and Websockets.
 *
 * The form of the Json returned is somewhat different between the two services.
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

    if (!context.params.isMember(jss::command) && !context.params.isMember(jss::method))
        return RpcCommandMissing;
    if (context.params.isMember(jss::command) && context.params.isMember(jss::method))
    {
        if (context.params[jss::command].asString() != context.params[jss::method].asString())
            return RpcUnknownCommand;
    }

    std::string const strCommand = context.params.isMember(jss::command)
        ? context.params[jss::command].asString()
        : context.params[jss::method].asString();

    JLOG(context.j.trace()) << "COMMAND:" << strCommand;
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

/**
 * Names the reason a command failed, for the span's error description.
 *
 * jss::error holds the error token, and an old-style handler reports it there
 * and nowhere else. A failure the reply does not name is described by the
 * status's own error code, which is the only reason left to report. Every
 * token is a compile-time string, so no request text reaches the description.
 *
 * @param status What the handler returned.
 * @param result The reply the handler filled in. The returned view can point
 * into it, so result must outlive the view.
 * @param replyHasError The caller's containsError(result), passed in so the
 * reply is not searched twice.
 * @return The error token, or "error" where neither source carries one.
 */
std::string_view
errorDescription(::rpc::Status const& status, json::Value const& result, bool replyHasError)
{
    if (replyHasError && result[jss::error].isString())
    {
        // asCString() asserts the type, then hands back the stored pointer
        // unchecked, and a string-typed json::Value may hold a null one. Both
        // checks are needed before that pointer becomes a view.
        if (char const* const token = result[jss::error].asCString(); token != nullptr)
            return token;
    }

    // A default status holds RpcSuccess, and byRef() returns one even when the
    // reply reports an error, so only a failing code names the reason here.
    // getErrorInfo() returns a reference into a static table, so its token
    // outlives this call.
    if (auto const* const code = std::get_if<::rpc::XrpldError>(&status.code);
        code != nullptr && *code != RpcSuccess)
        return getErrorInfo(*code).token.cStr();

    return rpc_span::val::error;
}

::rpc::Status
callMethod(JsonContext& context, Handler::Method method, std::string_view name, json::Value& result)
{
    // Scoped so this command nests under rpc.process and becomes the ambient
    // parent of any command-internal spans (e.g. pathfind.request). Coro-aware
    // storage keeps the scope correct across doRipplePathFind's yield. Internal
    // rather than Server: the inbound boundary is above rpc.process.
    auto span =
        ScopedSpanGuard(TraceCategory::Rpc, rpc_span::prefix::command, name, SpanRole::Internal);
    span.setAttribute(rpc_span::attr::command, name);
    span.setAttribute(rpc_span::attr::version, static_cast<int64_t>(context.apiVersion));
    span.setAttribute(
        rpc_span::attr::rpcRole,
        context.role == Role::ADMIN ? std::string_view(rpc_span::val::admin)
                                    : std::string_view(rpc_span::val::user));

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
        // Everything in here only feeds the span, and searching the reply is
        // not free, so a null guard pays for none of it. setError() and
        // setAttribute() are no-ops on a null guard, but their arguments are
        // not: with telemetry compiled out operator bool() is a constant false.
        if (span)
        {
            // Read after the handler ran, because a handler may raise its own
            // load type (pathfind charges a heavy burden).
            span.setAttribute(rpc_span::attr::loadType, context.loadType.label().c_str());
            // An old-style handler reports its error in the reply, not in the
            // Status: byRef() returns a default Status whatever happened.
            // Reading both covers every handler. Status::operator bool() is
            // true when there IS an error.
            bool const replyHasError = containsError(result);
            bool const failed = static_cast<bool>(ret) || replyHasError;
            // Two values only. rpc_status is a spanmetrics dimension, so every
            // value it can take becomes a Prometheus label and a metric series.
            span.setAttribute(
                rpc_span::attr::rpcStatus,
                failed ? std::string_view{rpc_span::val::error}
                       : std::string_view{rpc_span::val::success});
            // Error so a failed call answers {status.code=error}, for the codes
            // that never throw (rpcTOO_BUSY, rpcNO_PERMISSION, ...). Success
            // stays Unset: the spec reserves Ok for an operator asserting
            // verified success, and a tool may read it as suppressing errors.
            if (failed)
                span.setError(errorDescription(ret, result, replyHasError));
        }
        return ret;
    }
    catch (std::exception& e)
    {
        perfLog.rpcError(name, curId);
        JLOG(context.j.info()) << "Caught throw: " << e.what();
        span.recordException(e);
        span.setAttribute(rpc_span::attr::rpcStatus, rpc_span::val::error);

        if (context.loadType == resource::kFeeReferenceRpc)
            context.loadType = resource::kFeeExceptionRpc;

        injectError(RpcInternal, result);
        return RpcInternal;
    }
}

// Telemetry-only helper, so it is compiled out with telemetry off. Left
// running it would cost several json lookups, up to two string copies and a
// handler-table lookup on every failed request, for a name nobody records.
// Its result IS the span name, so `if (span)` cannot guard it: at that point
// no span exists to test. The single call site is gated the same way, which
// also keeps this file-static function referenced in both configurations.
#ifdef XRPL_ENABLE_TELEMETRY

// Resolve the span suffix / command attribute for a request that failed in
// fillHandler. The name comes from the handler registry, so only a registered
// handler name or the "unknown" label can reach the span; request text never
// does. That bounded set also bounds the Prometheus label the spanmetrics
// connector derives from it, and a real command still keeps its own error
// attribution: a submit rejected with rpcTOO_BUSY stays rpc.command.submit.
std::string_view
resolveCommandSpanName(JsonContext const& context)
{
    bool const hasCommand = context.params.isMember(jss::command);
    bool const hasMethod = context.params.isMember(jss::method);

    if (!hasCommand && !hasMethod)
        return rpc_span::val::unknownCommand;

    // A json array or object throws when asked for its string value, and no
    // non-string field names a handler. The reply's error code is already
    // decided, so naming the span must not be able to change it.
    if ((hasCommand && !context.params[jss::command].isString()) ||
        (hasMethod && !context.params[jss::method].isString()))
        return rpc_span::val::unknownCommand;

    // fillHandler() rejects a request that supplies both fields with differing
    // values as rpcUNKNOWN_COMMAND. Mirror that here, or the span would be
    // labelled with one of the two names and misattribute the error to a
    // command that was never dispatched.
    if (hasCommand && hasMethod &&
        context.params[jss::command].asString() != context.params[jss::method].asString())
        return rpc_span::val::unknownCommand;

    std::string const cmd = hasCommand ? context.params[jss::command].asString()
                                       : context.params[jss::method].asString();

    auto const* handler = getHandler(context.apiVersion, context.app.config().betaRpcApi, cmd);
    return (handler != nullptr) ? std::string_view{handler->name}
                                : std::string_view{rpc_span::val::unknownCommand};
}

#endif  // XRPL_ENABLE_TELEMETRY

}  // namespace

::rpc::Status
doCommand(rpc::JsonContext& context, json::Value& result)
{
    Handler const* handler = nullptr;
    if (auto const error = fillHandler(context, handler))
    {
        // Every statement below only feeds the error span, and the span name
        // itself comes from resolveCommandSpanName(), so there is no span
        // object to test with `if (span)`. With telemetry off the whole block
        // is compiled out and a storm of malformed requests pays nothing.
#ifdef XRPL_ENABLE_TELEMETRY
        // Bound the span name and command attribute to the finite set of
        // registered handler names (plus "unknown") — see the helper for why
        // raw request input must not reach the telemetry pipeline.
        auto const cmdName = resolveCommandSpanName(context);
        // Internal for the same reason as the success path above.
        auto span = ScopedSpanGuard(
            TraceCategory::Rpc, rpc_span::prefix::command, cmdName, SpanRole::Internal);
        span.setAttribute(rpc_span::attr::command, cmdName);
        // Mirror the attribute set callMethod() puts on a successful command
        // span, so error spans stay filterable by API version and role.
        span.setAttribute(rpc_span::attr::version, static_cast<int64_t>(context.apiVersion));
        span.setAttribute(
            rpc_span::attr::rpcRole,
            context.role == Role::ADMIN ? std::string_view(rpc_span::val::admin)
                                        : std::string_view(rpc_span::val::user));
        span.setAttribute(rpc_span::attr::rpcStatus, rpc_span::val::error);
        span.setError(getErrorInfo(error).token.cStr());
#endif  // XRPL_ENABLE_TELEMETRY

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

}  // namespace rpc
}  // namespace xrpl
