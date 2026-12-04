#pragma once

#include <xrpld/rpc/Role.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/json/json_value.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/server/InfoSub.h>

#include <memory>
#include <string_view>

namespace xrpl {

class Application;
class NetworkOPs;
class LedgerMaster;

namespace rpc {

/**
 * The context of information needed to call an RPC.
 */
struct Context
{
    beast::Journal const j;
    Application& app;
    resource::Charge& loadType;
    NetworkOPs& netOps;
    LedgerMaster& ledgerMaster;
    resource::Consumer& consumer;
    Role role;
    std::shared_ptr<JobQueue::Coro> coro;
    InfoSub::pointer infoSub;
    unsigned int apiVersion;
};

struct JsonContext : public Context
{
    /**
     * Data passed in from HTTP headers.
     */
    struct Headers
    {
        std::string_view user;
        std::string_view forwardedFor;
    };

    /**
     * The request. A handler cannot change it, so each secret in it keeps the
     * mark that it got where the request was parsed.
     */
    json::Value const params;

    Headers headers{};
};

template <class RequestType>
struct GRPCContext : public Context
{
    RequestType params;
};

}  // namespace rpc
}  // namespace xrpl
