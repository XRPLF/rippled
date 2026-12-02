#pragma once

#include <xrpld/rpc/Context.h>
#include <xrpld/rpc/detail/SpecBridge.hpp>

#include <xrpl/json/json_value.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>

#include <rpcspec/Errors.hpp>
#include <rpcspec/handlers/transaction_entry/Types.hpp>

#include <expected>
#include <functional>
#include <memory>
#include <optional>

namespace xrpl::rpc {

/**
 * @brief Handles the `transaction_entry` RPC method.
 *
 * The request is parsed by `::rpc::spec::handlers::transaction_entry`.
 */
class TransactionEntryHandler : public HandlerFor<::rpc::spec::handlers::transaction_entry::Input>
{
public:
    /**
     * @brief The data a `transaction_entry` request produces, written out by writeResult().
     */
    struct Output
    {
        std::shared_ptr<ReadView const> ledger;  ///< The ledger the request selected.
        std::optional<::rpc::Status> error;      ///< An error written with the ledger fields.
        std::shared_ptr<STTx const> tx;          ///< The transaction found.
        std::shared_ptr<STObject const> meta;    ///< The metadata of the transaction found.
    };

    /**
     * @brief Construct a handler for a single request.
     *
     * @param context The context of the request being handled.
     */
    explicit TransactionEntryHandler(JsonContext& context);

    /**
     * Looks the transaction up in the selected ledger.
     *
     * @param input The parsed request: the ledger selected, and the `tx_hash`
     *        read or the reason there is none.
     * @return The ledger with the transaction and its metadata, or the
     *         ledger with an error: `fieldNotFoundTransaction` (no
     *         `tx_hash`), `notYetImplemented` (the open ledger; from API
     *         version 3 it is `invalidParams` with a message),
     *         `malformedRequest` (`tx_hash` is not a hash),
     *         `transactionNotFound`. The unexpected Status when no ledger
     *         is selected.
     */
    [[nodiscard]] std::expected<Output, ::rpc::Status>
    process(Input const& input) const;

    /**
     * Writes the reply: the ledger fields, then either the error or the
     * transaction and its metadata.
     *
     * @param value The reply object written into.
     * @param output The result of `process`.
     * @note API versions 1 and 2 report an error as its token alone. From
     *       API version 3 the error also has its code and its message.
     */
    void
    writeResult(json::Value& value, Output const& output) const;

private:
    std::reference_wrapper<JsonContext> context_;
};

}  // namespace xrpl::rpc
