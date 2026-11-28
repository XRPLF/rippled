#pragma once

#include <xrpld/rpc/handlers/ledger/Ledger.h>

#include <xrpl/json/json_value.h>

namespace xrpl {

json::Value
doAccountObjects(rpc::JsonContext&);
json::Value
doAccountTx(rpc::JsonContext&);
json::Value
doAMMInfo(rpc::JsonContext&);
json::Value
doBookOffers(rpc::JsonContext&);
json::Value
doBlackList(rpc::JsonContext&);
json::Value
doCanDelete(rpc::JsonContext&);
json::Value
doChannelAuthorize(rpc::JsonContext&);
json::Value
doChannelVerify(rpc::JsonContext&);
json::Value
doConnect(rpc::JsonContext&);
json::Value
doConsensusInfo(rpc::JsonContext&);
json::Value
doFeature(rpc::JsonContext&);
json::Value
doFee(rpc::JsonContext&);
json::Value
doFetchInfo(rpc::JsonContext&);
json::Value
doGatewayBalances(rpc::JsonContext&);
json::Value
doGetCounts(rpc::JsonContext&);
json::Value
doGetAggregatePrice(rpc::JsonContext&);
/**
 * Closes the open ledger on a stand-alone server.
 *
 * @param context The request. Its `params` are not read.
 * @return `ledger_current_index` of the ledger the close opens, or
 *         `notStandAlone` when the server is on a network.
 */
json::Value
doLedgerAccept(rpc::JsonContext& context);
json::Value
doLedgerCleaner(rpc::JsonContext&);
json::Value
doLedgerClosed(rpc::JsonContext&);
json::Value
doLedgerCurrent(rpc::JsonContext&);
json::Value
doLedgerData(rpc::JsonContext&);
json::Value
doLedgerEntry(rpc::JsonContext&);
json::Value
doLedgerHeader(rpc::JsonContext&);
json::Value
doLedgerRequest(rpc::JsonContext&);
json::Value
doLogLevel(rpc::JsonContext&);
json::Value
doLogRotate(rpc::JsonContext&);
json::Value
doManifest(rpc::JsonContext&);
json::Value
doNoRippleCheck(rpc::JsonContext&);
json::Value
doOwnerInfo(rpc::JsonContext&);
json::Value
doPathFind(rpc::JsonContext&);
json::Value
doPause(rpc::JsonContext&);
json::Value
doPeers(rpc::JsonContext&);
json::Value
doPing(rpc::JsonContext const&);
json::Value
doPrint(rpc::JsonContext&);
json::Value
doRandom(rpc::JsonContext const&);
json::Value
doResume(rpc::JsonContext&);
json::Value
doPeerReservationsAdd(rpc::JsonContext&);
json::Value
doPeerReservationsDel(rpc::JsonContext&);
json::Value
doPeerReservationsList(rpc::JsonContext&);
json::Value
doRipplePathFind(rpc::JsonContext&);
json::Value
doServerDefinitions(rpc::JsonContext&);
json::Value
doServerInfo(rpc::JsonContext&);  // for humans
json::Value
doServerState(rpc::JsonContext&);  // for machines
json::Value
doSign(rpc::JsonContext&);
json::Value
doSignFor(rpc::JsonContext&);
/**
 * Applies a transaction to a copy of the open ledger and does not submit it.
 *
 * The server gives a value to `Sequence`, `Fee`, `SigningPubKey` and
 * `TxnSignature` when the transaction has none, and to `NetworkID` when the
 * transaction has none and the network ID of the server is above 1024.
 *
 * @param context The request. `params` has `tx_blob` or `tx_json`, and
 *        optionally `binary`. A signing secret is refused.
 * @return The result of the dry run, or an error object with
 *         `error_exception`: `invalidTransaction` when the transaction does
 *         not build, `internalSimulate` when the dry run throws.
 */
json::Value
doSimulate(rpc::JsonContext& context);
json::Value
doStop(rpc::JsonContext&);
/**
 * Submits a transaction to the network.
 *
 * @param context The request. `params` has `tx_blob` (signed), or `tx_json`
 *        with a signing secret (deprecated), and optionally `fail_hard`.
 * @return The engine result and the transaction, or an error object:
 *         `invalidTransaction` when the blob does not decode or fails the
 *         local checks, `internalSubmit` when processing throws,
 *         `internalJson` when building the reply throws.
 */
json::Value
doSubmit(rpc::JsonContext& context);
json::Value
doSubmitMultiSigned(rpc::JsonContext&);
/**
 * Registers the streams, accounts, books and MPT issuances that the request
 * names, for its connection or for the `url` that it names.
 *
 * The first `subscribe` call of a subscriber fixes its API version, also
 * when the call fails a later check. A call that names another version gets
 * `apiVersionConflict` and changes nothing.
 *
 * From rpc::kApiMinimumSpecVersion a call gets `invalidParams` for an old
 * name (see rpc::refusedSubscriptionName()) and, as an admin call with a
 * `url`, for `username`, `password` or a login inside the `url`. Such a call
 * fixes no version.
 *
 * @param context The request, its connection and the server.
 * @return The first messages of the streams that have one, or an error object.
 */
json::Value
doSubscribe(rpc::JsonContext&);
json::Value
doTxJson(rpc::JsonContext&);
json::Value
doTxHistory(rpc::JsonContext&);
json::Value
doTxReduceRelay(rpc::JsonContext&);
json::Value
doUnlList(rpc::JsonContext&);
/**
 * Removes the streams, accounts, books and MPT issuances that the request
 * names from its connection or from the `url` that it names. A request with
 * a `url` then removes the subscriber of the `url`.
 *
 * From rpc::kApiMinimumSpecVersion a call gets `invalidParams` for an old
 * name (see rpc::refusedSubscriptionName()).
 *
 * @param context The request, its connection and the server.
 * @return An empty object, or an error object.
 */
json::Value
doUnsubscribe(rpc::JsonContext&);
json::Value
doValidationCreate(rpc::JsonContext const&);
json::Value
doWalletPropose(rpc::JsonContext const&);
json::Value
doValidators(rpc::JsonContext&);
json::Value
doValidatorListSites(rpc::JsonContext&);
json::Value
doValidatorInfo(rpc::JsonContext&);
json::Value
doVaultInfo(rpc::JsonContext const&);
}  // namespace xrpl
