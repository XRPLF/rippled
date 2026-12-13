#include <xrpld/app/main/Application.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/RPCHelpers.h>
#include <xrpld/rpc/detail/RPCLedgerHelpers.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/Log.h>
#include <xrpl/basics/Number.h>
#include <xrpl/core/Job.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Issue.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/NetworkOPs.h>

#include <cstdint>
#include <memory>
#include <optional>

namespace xrpl {

/**
 * option_book_offers: list the OptionOffers of one option series (XLS-62).
 *
 * Parameters: asset {currency, issuer}, strike_price (an amount), expiration
 * (a string that holds the expiration time), and the usual ledger selectors,
 * limit and marker.
 */
json::Value
doOptionBookOffers(rpc::JsonContext& context)
{
    if (context.app.getJobQueue().getJobCountGE(JtClient) > 200)
        return rpcError(RpcTooBusy);

    std::shared_ptr<ReadView const> lpLedger;
    auto jvResult = rpc::lookupLedger(lpLedger, context);

    if (!lpLedger)
        return jvResult;

    if (!context.params.isMember(jss::strike_price))
        return rpc::missingFieldError(jss::strike_price);

    if (!context.params.isMember(jss::asset))
        return rpc::missingFieldError(jss::asset);

    json::Value const& strikePriceJson = context.params[jss::strike_price];
    if (!strikePriceJson.isObjectOrNull())
        return rpc::objectFieldError(jss::strike_price);

    STAmount strikePrice;
    if (strikePriceJson.isMember(jss::value))
    {
        if (!strikePriceJson[jss::value].isString())
            return rpc::expectedFieldError("strike_price.value", "string");

        if (!amountFromJsonNoThrow(strikePrice, strikePriceJson))
            return rpc::invalidFieldError(jss::value);
    }

    json::Value const& asset = context.params[jss::asset];
    if (!asset.isObjectOrNull())
        return rpc::objectFieldError(jss::asset);

    Currency currency;
    if (!toCurrency(currency, asset[jss::currency].asString()))
    {
        JLOG(context.j.info()) << "Bad asset currency.";
        return rpc::makeError(RpcSrcCurMalformed, "Invalid field 'asset.currency', bad currency.");
    }

    AccountID issuer;
    if (asset.isMember(jss::issuer))
    {
        if (!asset[jss::issuer].isString())
            return rpc::expectedFieldError("asset.issuer", "string");

        if (!toIssuer(issuer, asset[jss::issuer].asString()))
            return rpc::makeError(RpcSrcIsrMalformed, "Invalid field 'asset.issuer', bad issuer.");

        if (issuer == noAccount())
        {
            return rpc::makeError(
                RpcSrcIsrMalformed, "Invalid field 'asset.issuer', bad issuer account one.");
        }
    }
    else
    {
        issuer = xrpAccount();
    }

    if (isXRP(currency) && !isXRP(issuer))
    {
        return rpc::makeError(
            RpcSrcIsrMalformed, "Unneeded field 'asset.issuer' for XRP currency specification.");
    }

    if (!isXRP(currency) && isXRP(issuer))
    {
        return rpc::makeError(
            RpcSrcIsrMalformed, "Invalid field 'asset.issuer', expected non-XRP issuer.");
    }

    std::optional<std::uint32_t> expiration;
    if (context.params.isMember(jss::expiration))
    {
        if (!context.params[jss::expiration].isString())
            return rpc::expectedFieldError(jss::expiration, "string");

        expiration = context.params[jss::expiration].asUInt();
        if (*expiration == 0)
            return rpc::invalidFieldError(jss::expiration);
    }

    unsigned int limit = 0;
    if (auto err = readLimitField(limit, rpc::tuning::kBookOffers, context))
        return *err;

    json::Value const jvMarker(
        context.params.isMember(jss::marker) ? context.params[jss::marker]
                                             : json::Value(json::ValueType::Null));

    auto const strike = static_cast<std::int64_t>(Number(strikePrice));
    context.netOps.getOptionBookPage(
        lpLedger,
        Issue(currency, issuer),
        strike,
        expiration.value_or(0),
        limit,
        jvMarker,
        jvResult);

    context.loadType = resource::kFeeMediumBurdenRpc;

    return jvResult;
}

}  // namespace xrpl
