#pragma once

#include <test/jtx/Env.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ApiVersion.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Consumer.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/NetworkOPs.h>

#include <utility>

namespace xrpl::test::jtx {

/**
 * The context of a handler that a test calls directly.
 *
 * It owns the charge and the consumer that the context refers to.
 */
struct HandlerContext
{
    resource::Charge loadType = resource::kFeeReferenceRpc;  ///< The charge of the request.
    resource::Consumer consumer;                             ///< The client of the request.
    rpc::JsonContext context;                                ///< What the handler receives.

    /**
     * Builds the context of a request at the default API version.
     *
     * @param env The environment whose application serves the request.
     * @param role The role of the client.
     * @param netOps The operations object that the handler calls.
     * @param journal The journal that the handler writes to.
     * @param params The parameters of the request.
     */
    HandlerContext(
        Env& env,
        Role role,
        NetworkOPs& netOps,
        beast::Journal journal,
        json::Value params = {})
        : context{
              rpc::Context{
                  .j = journal,
                  .app = env.app(),
                  .loadType = loadType,
                  .netOps = netOps,
                  .ledgerMaster = env.app().getLedgerMaster(),
                  .consumer = consumer,
                  .role = role,
                  .coro = {},
                  .infoSub = {},
                  .apiVersion = rpc::kApiVersionIfUnspecified,
              },
              std::move(params),
              rpc::JsonContext::Headers(),
          }
    {
    }
};

}  // namespace xrpl::test::jtx
