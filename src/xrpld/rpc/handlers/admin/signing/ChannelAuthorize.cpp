#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/RPCHelpers.h>

#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PayChan.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>

#include <cstdint>
#include <exception>
#include <optional>
#include <utility>

namespace xrpl {

// {
//   secret_key: <signing_secret_key>
//   key_type: optional; ed25519, secp256k1, or dilithium (default to secp256k1)
//             or falcon
//             or shrincs
//             or sphincs
//   channel_id: 256-bit channel id
//   drops: 64-bit uint (as string)
// }
json::Value
doChannelAuthorize(rpc::JsonContext& context)
{
    if (context.role != Role::ADMIN && !context.app.config().canSign())
    {
        return rpc::makeError(RpcNotSupported, "Signing is not supported by this server.");
    }

    context.loadType = resource::kFeeHeavyBurdenRpc;

    auto const& params(context.params);
    for (auto const& p : {jss::channel_id, jss::amount})
    {
        if (!params.isMember(p))
            return rpc::missingFieldError(p);
    }

    // Compatibility if a key type isn't specified. If it is, the
    // keypairForSignature code will validate parameters and return
    // the appropriate error.
    if (!params.isMember(jss::key_type) && !params.isMember(jss::secret))
        return rpc::missingFieldError(jss::secret);

    json::Value result;
    std::optional<std::pair<PublicKey, SecretKey>> const keyPair =
        rpc::keypairForSignature(params, result, context.apiVersion);

    XRPL_ASSERT(
        keyPair || rpc::containsError(result),
        "xrpl::doChannelAuthorize : valid keyPair or an error");
    if (!keyPair || rpc::containsError(result))
        return result;

    PublicKey const& pk = keyPair->first;
    SecretKey const& sk = keyPair->second;

    // A payment channel takes no uov key, so uov gets the result of a key
    // type that is not known.
    if (publicKeyType(pk) == KeyType::UOV)
    {
        if (context.apiVersion > 1u)
            return rpc::makeError(RpcBadKeyType);
        return rpc::invalidFieldError(jss::key_type);
    }

    if (!params[jss::channel_id].isString())
        return rpcError(RpcInvalidParams);

    UInt256 channelId;
    if (!channelId.parseHex(params[jss::channel_id].asString()))
        return rpcError(RpcChannelMalformed);

    std::optional<std::uint64_t> const optDrops =
        params[jss::amount].isString() ? toUInt64(params[jss::amount].asString()) : std::nullopt;

    if (!optDrops)
        return rpcError(RpcChannelAmtMalformed);

    std::uint64_t const drops = *optDrops;

    Serializer msg;
    serializePayChanAuthorization(msg, channelId, XRPAmount(drops));

    try
    {
        auto const buf = sign(pk, sk, msg.slice());
        result[jss::signature] = strHex(buf);
    }
    catch (std::exception const& ex)
    {
        // LCOV_EXCL_START
        result = rpc::makeError(
            RpcInternal, "Exception occurred during signing: " + std::string(ex.what()));
        // LCOV_EXCL_STOP
    }
    return result;
}

}  // namespace xrpl
