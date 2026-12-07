#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/OpenLedger.h>
#include <xrpld/app/misc/OnChainManifests.h>
#include <xrpld/app/misc/Transaction.h>
#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/TransactionSign.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/RPCErr.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/apply.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace xrpl {

static std::expected<NetworkOPs::FailHard, json::Value>
getFailHard(rpc::JsonContext const& context)
{
    if (context.params.isMember(jss::fail_hard) && !context.params[jss::fail_hard].isBool())
    {
        return std::unexpected(rpc::expectedFieldError(jss::fail_hard, "boolean"));
    }
    return NetworkOPs::doFailHard(
        context.params.isMember(jss::fail_hard) && context.params[jss::fail_hard].asBool());
}

// {
//   tx_blob: <string> XOR tx_json: <object>,
//   secret: <secret>
// }
json::Value
doSubmit(rpc::JsonContext& context)
{
    json::Value jvResult;

    context.loadType = resource::kFeeMediumBurdenRpc;

    bool const hasManifest = context.params.isMember(jss::manifest);
    bool const hasTxBlob = context.params.isMember(jss::tx_blob);

    if (hasManifest && hasTxBlob)
    {
        return rpc::makeError(
            RpcInvalidParams, "Specify exactly one of either `tx_blob` or `manifest`");
    }

    if (!hasTxBlob && !hasManifest)
    {
        auto const failType = getFailHard(context);
        if (!failType)
            return failType.error();

        if (context.role != Role::ADMIN && !context.app.config().canSign())
            return rpc::makeError(RpcNotSupported, "Signing is not supported by this server.");

        auto ret = rpc::transactionSubmit(
            context.params,
            context.apiVersion,
            *failType,
            context.role,
            context.ledgerMaster.getValidatedLedgerAge(),
            context.app,
            rpc::getProcessTxnFn(context.netOps));

        ret[jss::deprecated] =
            "Signing support in the 'submit' command has been "
            "deprecated and will be removed in a future version "
            "of the server. Please migrate to a standalone "
            "signing tool.";

        return ret;
    }

    std::shared_ptr<STTx const> stTx;

    if (hasManifest)
    {
        // OnChainManifests amendment accepts a manifest submission here; turn
        // it into the transaction that carries it.
        auto const view = context.app.getOpenLedger().current();

        // The envelope has no account signature; checkValidity() accepts it
        // only with OnChainManifests.
        if (!view->rules().enabled(featureOnChainManifests))
        {
            return rpc::makeError(RpcNotEnabled, "The OnChainManifests amendment is not enabled.");
        }

        if (!context.params[jss::manifest].isString())
            return rpcError(RpcInvalidParams);

        auto const raw = strUnHex(context.params[jss::manifest].asString());
        if (!raw || raw->empty())
            return rpcError(RpcInvalidParams);

        auto const manifest = deserializeManifest(makeSlice(*raw), context.j);
        auto tx = [&] -> std::optional<STTx> {
            if (!manifest || !manifest->verify())
                return std::nullopt;

            // The envelope carries the sequence of the master key's account,
            // or 0 when the open ledger has no such account.
            auto const sleAccount = view->read(keylet::account(calcAccountID(manifest->masterKey)));
            return makeSetManifestTx(
                *manifest,
                context.app.getNetworkIDService().getNetworkID(),
                sleAccount ? sleAccount->at(sfSequence) : 0,
                view->fees().base);
        }();

        if (!tx)
        {
            return rpc::makeError(
                RpcInvalidParams,
                "The manifest does not parse or verify, or it has no canonical Fee.");
        }

        stTx = std::make_shared<STTx const>(std::move(*tx));
    }
    else
    {
        auto ret = strUnHex(context.params[jss::tx_blob].asString());

        if (!ret || ret->empty())
            return rpcError(RpcInvalidParams);

        SerialIter sitTrans(makeSlice(*ret));

        try
        {
            stTx = std::make_shared<STTx const>(std::ref(sitTrans));
        }
        // LCOV_EXCL_START the arc not taken is an exception that is not a std::exception
        catch (std::exception& e)
        // LCOV_EXCL_STOP
        {
            jvResult[jss::error] = "invalidTransaction";
            jvResult[jss::error_exception] = e.what();

            return jvResult;
        }
    }

    {
        // No verdict is forced for a SetManifest: only checkValidity() verifies
        // the signatures of its manifest.
        if (!context.app.checkSigs() && !hasManifestAuthorityMarkers(*stTx))
        {
            forceValidity(
                context.app.getHashRouter(), stTx->getTransactionID(), Validity::SigGoodOnly);
        }
        auto const current = context.ledgerMaster.getCurrentLedger();
        auto const ingress =
            checkIngressValidity(context.app, *stTx, current->rules(), current.get());
        if (ingress.validity != Validity::Valid)
        {
            jvResult[jss::error] = "invalidTransaction";
            jvResult[jss::error_exception] = "fails local checks: " + ingress.reason;

            return jvResult;
        }
    }

    std::string reason;
    auto transaction = std::make_shared<Transaction>(stTx, reason, context.app);
    // LCOV_EXCL_START getTransactionID() returns a member and does not
    // throw, so the status is NEW
    if (transaction->getStatus() != TransStatus::NEW)
    {
        jvResult[jss::error] = "invalidTransaction";
        jvResult[jss::error_exception] = "fails local checks: " + reason;

        return jvResult;
    }
    // LCOV_EXCL_STOP

    try
    {
        auto const failType = getFailHard(context);
        if (!failType)
            return failType.error();

        context.netOps.processTransaction(transaction, isUnlimited(context.role), true, *failType);
    }
    catch (std::exception& e)
    {
        jvResult[jss::error] = "internalSubmit";
        jvResult[jss::error_exception] = e.what();

        return jvResult;
    }

    try
    {
        jvResult[jss::tx_json] = transaction->getJson(JsonOptions::Values::None);
        jvResult[jss::tx_blob] = strHex(transaction->getSTransaction()->getSerializer().peekData());

        // LCOV_EXCL_START processTransaction gave the transaction a result
        if (temUNCERTAIN != transaction->getResult())
        // LCOV_EXCL_STOP
        {
            std::string sToken;
            std::string sHuman;

            transResultInfo(transaction->getResult(), sToken, sHuman);

            jvResult[jss::engine_result] = sToken;
            jvResult[jss::engine_result_code] = transaction->getResult();
            jvResult[jss::engine_result_message] = sHuman;

            auto const submitResult = transaction->getSubmitResult();

            jvResult[jss::accepted] = submitResult.any();
            jvResult[jss::applied] = submitResult.applied;
            jvResult[jss::broadcast] = submitResult.broadcast;
            jvResult[jss::queued] = submitResult.queued;
            jvResult[jss::kept] = submitResult.kept;

            if (auto currentLedgerState = transaction->getCurrentLedgerState())
            {
                jvResult[jss::account_sequence_next] =
                    safeCast<json::Value::UInt>(currentLedgerState->accountSeqNext);
                jvResult[jss::account_sequence_available] =
                    safeCast<json::Value::UInt>(currentLedgerState->accountSeqAvail);
                jvResult[jss::open_ledger_cost] = to_string(currentLedgerState->minFeeRequired);
                jvResult[jss::validated_ledger_index] =
                    safeCast<json::Value::UInt>(currentLedgerState->validatedLedger);
            }
        }

        return jvResult;
    }
    // LCOV_EXCL_START the JSON build throws only when an allocation fails
    catch (std::exception& e)
    {
        jvResult[jss::error] = "internalJson";
        jvResult[jss::error_exception] = e.what();

        return jvResult;
    }
    // LCOV_EXCL_STOP
}

}  // namespace xrpl
