#pragma once

#include <xrpld/core/Config.h>
#include <xrpld/rpc/Role.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/NetworkOPs.h>

#include <chrono>
#include <expected>
#include <functional>
#include <memory>

namespace xrpl {

class Application;
class LoadFeeTrack;
class Transaction;
class TxQ;

namespace rpc {

/**
 * The `deprecated` field of the `sign` and `sign_for` responses.
 */
inline constexpr char const* kSigningDeprecatedMessage =
    "This command has been deprecated and will be "
    "removed in a future version of the server. Please "
    "migrate to a standalone signing tool.";

json::Value
getCurrentNetworkFee(
    Role const role,
    Config const& config,
    LoadFeeTrack const& feeTrack,
    TxQ const& txQ,
    Application const& app,
    json::Value const& tx,
    int mult = tuning::kDefaultAutoFillFeeMultiplier,
    int div = tuning::kDefaultAutoFillFeeDivisor);

/**
 * Fill in the fee on behalf of the client.
 * This is called when the client does not explicitly specify the fee.
 * The client may also put a ceiling on the amount of the fee. This ceiling
 * is expressed as a multiplier based on the current ledger's fee schedule.
 *
 * JSON fields
 *
 * "Fee"   The fee paid by the transaction. Omitted when the client
 *         wants the fee filled in.
 *
 * "fee_mult_max"  A multiplier applied to the current ledger's transaction
 *                 fee that caps the maximum fee the server should auto fill.
 *                 If this optional field is not specified, then a default
 *                 multiplier is used.
 * "fee_div_max"   A divider applied to the current ledger's transaction
 *                 fee that caps the maximum fee the server should auto fill.
 *                 If this optional field is not specified, then a default
 *                 divider (1) is used. "fee_mult_max" and "fee_div_max"
 *                 are both used such that the maximum fee will be
 *                 `base * fee_mult_max / fee_div_max` as an integer.
 *
 * @param request    The JSON request. Its "tx_json" field is the
 *                   transaction to fill in.
 * @param role       Identifies if this is called by an administrative endpoint.
 * @param doAutoFill If false, a missing fee is an error.
 * @param config     The server configuration.
 * @param feeTrack   The load-based fee tracker.
 * @param txQ        The transaction queue.
 * @param app        The application.
 *
 * @return         A JSON object containing the error results, if any
 */
json::Value
checkFee(
    json::Value& request,
    Role const role,
    bool doAutoFill,
    Config const& config,
    LoadFeeTrack const& feeTrack,
    TxQ const& txQ,
    Application const& app);

/**
 * Estimate the base fee for a transaction in a ledger.
 *
 * The estimate is not scaled for server load or fee escalation. If the
 * transaction is malformed or its fee cannot be calculated, the ledger's base
 * fee is returned.
 *
 * @param view The ledger to calculate the fee against.
 * @param tx The transaction JSON. It is taken by value, so the caller's object
 *           is not changed.
 * @return The estimated fee.
 */
[[nodiscard]] XRPAmount
getTxFee(ReadView const& view, json::Value tx);

// Return a std::function<> that calls NetworkOPs::processTransaction.
using ProcessTransactionFn = std::function<void(
    std::shared_ptr<Transaction>& transaction,
    bool bUnlimited,
    bool bLocal,
    NetworkOPs::FailHard failType)>;

inline ProcessTransactionFn
getProcessTxnFn(NetworkOPs& netOPs)
{
    return [&netOPs](
               std::shared_ptr<Transaction>& transaction,
               bool bUnlimited,
               bool bLocal,
               NetworkOPs::FailHard failType) {
        netOPs.processTransaction(transaction, bUnlimited, bLocal, failType);
    };
}

/**
 * Read the optional `fail_hard` request field.
 *
 * @return The requested FailHard mode, or an invalidParams error if
 *         `fail_hard` is present but not a boolean.
 */
std::expected<NetworkOPs::FailHard, json::Value>
getFailHard(json::Value const& params);

/**
 * Returns a json::ValueType::Object.
 */
json::Value
transactionSign(
    json::Value params,  // Passed by value so it can be modified locally.
    unsigned apiVersion,
    NetworkOPs::FailHard failType,
    Role role,
    std::chrono::seconds validatedLedgerAge,
    Application& app);

/**
 * Returns a json::ValueType::Object.
 */
json::Value
transactionSubmit(
    json::Value params,  // Passed by value so it can be modified locally.
    unsigned apiVersion,
    NetworkOPs::FailHard failType,
    Role role,
    std::chrono::seconds validatedLedgerAge,
    Application& app,
    ProcessTransactionFn const& processTransaction);

/**
 * Returns a json::ValueType::Object.
 */
json::Value
transactionSignFor(
    json::Value params,  // Passed by value so it can be modified locally.
    unsigned apiVersion,
    NetworkOPs::FailHard failType,
    Role role,
    std::chrono::seconds validatedLedgerAge,
    Application& app);

/**
 * Returns a json::ValueType::Object.
 */
json::Value
transactionSubmitMultiSigned(
    json::Value params,  // Passed by value so it can be modified locally.
    unsigned apiVersion,
    NetworkOPs::FailHard failType,
    Role role,
    std::chrono::seconds validatedLedgerAge,
    Application& app,
    ProcessTransactionFn const& processTransaction);

}  // namespace rpc
}  // namespace xrpl
