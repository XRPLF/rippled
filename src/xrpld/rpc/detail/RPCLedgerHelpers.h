#pragma once

#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/Tuning.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/ledger/Ledger.h>
#include <xrpl/server/NetworkOPs.h>

#include <org/xrpl/rpc/v1/ledger.pb.h>
#include <rpcspec/Errors.hpp>
#include <rpcspec/Ledger.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

namespace xrpl {

class ReadView;
class Transaction;

namespace rpc {

struct JsonContext;

/**
 * @brief Retrieves a ledger by its hash.
 *
 * This function attempts to find and fill the provided ledger pointer with the
 * ledger corresponding to the specified hash. If the operation is successful,
 * the ledger pointer will be set; otherwise, an error status is returned.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param ledgerHash The hash of the ledger to retrieve.
 * @param context The RPC context containing request parameters and environment.
 * @return Status indicating success or failure of the operation.
 */
template <class T>
::rpc::Status
getLedger(T& ledger, UInt256 const& ledgerHash, Context const& context);

/**
 * @brief Retrieves a ledger by its sequence index.
 *
 * This function attempts to find and fill the provided ledger pointer with the
 * ledger corresponding to the specified sequence index. If the operation is
 * successful, the ledger pointer will be set; otherwise, an error status is
 * returned.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param ledgerIndex The sequence index of the ledger to retrieve.
 * @param context The RPC context containing request parameters and environment.
 * @return Status indicating success or failure of the operation.
 */
template <class T>
::rpc::Status
getLedger(T& ledger, uint32_t ledgerIndex, Context const& context);

/**
 * @brief Retrieves a ledger specified by a `LedgerShortcut`.
 *
 * This function attempts to find and fill the provided ledger pointer with the
 * ledger corresponding to the specified shortcut. If the operation is
 * successful, the ledger pointer will be set; otherwise, an error status is
 * returned.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param shortcut The shortcut specifying which ledger to retrieve.
 * @param context The RPC context containing request parameters and environment.
 * @return Status indicating success or failure of the operation.
 */
template <class T>
::rpc::Status
getLedger(T& ledger, ::rpc::spec::LedgerShortcut shortcut, Context const& context);

/**
 * @brief Retrieves the ledger a spec-parsed request selects.
 *
 * An unspecified selection means the current ledger.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param specifier The ledger the request selects.
 * @param context The RPC context.
 * @return Status indicating success or failure of the operation.
 */
template <class T>
::rpc::Status
getLedger(T& ledger, ::rpc::spec::LedgerSpecifier const& specifier, Context const& context);

/**
 * @brief Writes the fields that identify a ledger into a result.
 *
 * A closed ledger gets `ledger_hash` and `ledger_index`, an open one
 * `ledger_current_index`, and both get `validated`.
 *
 * @param ledger The ledger to describe.
 * @param context The RPC context.
 * @param result Reference to a json::Value to be filled with ledger data.
 */
void
injectLedgerFields(ReadView const& ledger, Context const& context, json::Value& result);

/**
 * Refuses the `ledger` member of a request that is served at
 * rpc::kApiMinimumSpecVersion or above.
 *
 * Such a request selects its ledger with `ledger_index` or `ledger_hash`.
 * Call it before the ledger of a request is looked up.
 *
 * @param context The request.
 * @return The `invalidParams` status with a message that names the two
 *         members, or nullopt when the request has no `ledger` member or is
 *         served at a lower version.
 */
[[nodiscard]] std::optional<::rpc::Status>
refusedLedgerField(JsonContext const& context);

/**
 * @brief Looks up a ledger from a request and returns a json::Value with either
 * an error or ledger data.
 *
 * This function attempts to find a ledger based on the parameters in the given
 * JsonContext. On success, the ledger pointer is filled and a json::Value
 * representing the ledger is returned. On failure, a json::Value describing the
 * error is returned. A request that refusedLedgerField() refuses is a failure.
 *
 * @param ledger Reference to a shared pointer to the ledger to be filled.
 * @param context The RPC JsonContext containing request parameters and
 * environment.
 * @return json::Value containing either the ledger data or an error
 * description.
 */
json::Value
lookupLedger(std::shared_ptr<ReadView const>&, JsonContext const&);

/**
 * @brief Looks up a ledger from a request and fills a json::Value with ledger
 * data.
 *
 * This function attempts to find a ledger based on the parameters in the given
 * JsonContext. On success, the ledger pointer is filled and the result
 * parameter is populated with ledger data. On failure, an error status is
 * returned. A request that refusedLedgerField() refuses is a failure.
 *
 * @param ledger Reference to a shared pointer to the ledger to be filled.
 * @param context The RPC JsonContext containing request parameters and
 * environment.
 * @param result Reference to a json::Value to be filled with ledger data.
 * @return Status indicating success or failure of the operation.
 */
::rpc::Status
lookupLedger(std::shared_ptr<ReadView const>&, JsonContext const&, json::Value& result);

/**
 * @brief Retrieves a ledger from a gRPC request context.
 *
 * This function attempts to find and fill the provided ledger pointer based on
 * the parameters in the given gRPC context. On success, the ledger pointer is
 * filled.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @tparam R Type of the gRPC request.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param context The gRPC context containing request parameters and
 * environment.
 * @return Status indicating success or failure of the operation.
 */
template <class T, class R>
::rpc::Status
ledgerFromRequest(T& ledger, GRPCContext<R> const& context);

/**
 * @brief Retrieves a ledger based on a LedgerSpecifier.
 *
 * This function attempts to find and fill the provided ledger pointer based on
 * the specified LedgerSpecifier. On success, the ledger pointer is filled.
 *
 * @tparam T Type of the ledger pointer to be filled.
 * @param ledger Reference to the ledger pointer to be filled.
 * @param specifier The LedgerSpecifier describing which ledger to retrieve.
 * @param context The RPC context containing request parameters and environment.
 * @return Status indicating success or failure of the operation.
 */
template <class T>
::rpc::Status
ledgerFromSpecifier(
    T& ledger,
    org::xrpl::rpc::v1::LedgerSpecifier const& specifier,
    Context const& context);

/**
 * @brief Retrieves or acquires a ledger based on the parameters provided in the
 * given JsonContext.
 *
 * This function differs from the other ledger getter functions in this file in
 * that it attempts to either retrieve an existing ledger or acquire it if it is
 * not already available, based on the context of the RPC request. It returns an
 * Expected containing either a shared pointer to the requested immutable Ledger
 * object or a json::Value describing an error. Unlike the other getLedger or
 * lookupLedger functions, which typically fill a provided ledger pointer or
 * result object and return a Status, this function encapsulates both the result
 * and error in a single return value, making it easier to handle success and
 * failure cases in a unified way.
 *
 * @param context The RPC JsonContext containing request parameters and
 * environment.
 * @return std::expected<std::shared_ptr<Ledger const>, json::Value>
 *         On success, contains a shared pointer to the requested Ledger.
 *         On failure, contains a json::Value describing the error.
 */
std::expected<std::shared_ptr<Ledger const>, json::Value>
getOrAcquireLedger(rpc::JsonContext const& context);

}  // namespace rpc

}  // namespace xrpl
