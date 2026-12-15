#include <xrpld/rpc/detail/SyntheticFields.h>

#include <xrpld/rpc/DeliveredAmount.h>
#include <xrpld/rpc/MPTokenIssuanceID.h>

#include <xrpl/json/json_value.h>
#include <xrpl/protocol/NFTokenID.h>
#include <xrpl/protocol/NFTokenOfferID.h>

#include <memory>
#include <utility>

namespace xrpl::rpc {

namespace {

/**
 * Builds the synthetic fields in an empty object, then moves them into
 * `metadata`. `source` is the ReadView or JsonContext for the delivered amount.
 */
template <class LedgerSource>
void
insertAllSynthetic(
    json::Value& metadata,
    LedgerSource const& source,
    std::shared_ptr<STTx const> const& transaction,
    TxMeta const& transactionMeta)
{
    json::Value synthetic(json::ValueType::Object);
    insertDeliveredAmount(synthetic, source, transaction, transactionMeta);
    insertNFTokenID(synthetic, transaction, transactionMeta);
    insertNFTokenOfferID(synthetic, transaction, transactionMeta);
    insertMPTokenIssuanceID(synthetic, transaction, transactionMeta);
    for (auto const& key : synthetic.getMemberNames())
        metadata[key] = std::move(synthetic[key]);
}

}  // namespace

void
insertAllSyntheticInJson(
    json::Value& metadata,
    ReadView const& ledger,
    std::shared_ptr<STTx const> const& transaction,
    TxMeta const& transactionMeta)
{
    insertAllSynthetic(metadata, ledger, transaction, transactionMeta);
}

void
insertAllSyntheticInJson(
    json::Value& metadata,
    JsonContext const& context,
    std::shared_ptr<STTx const> const& transaction,
    TxMeta const& transactionMeta)
{
    insertAllSynthetic(metadata, context, transaction, transactionMeta);
}

}  // namespace xrpl::rpc
