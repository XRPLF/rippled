#pragma once

#include <xrpl/json/json_forwards.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TxMeta.h>

#include <memory>

namespace xrpl {

class ReadView;

namespace rpc {

struct JsonContext;

/**
 * Adds all synthetic fields to transaction metadata JSON.
 * This includes delivered amount, NFT synthetic fields, and MPToken issuance
 * ID.
 *
 * The fields are built in a separate object and then moved into `metadata`,
 * so the inserters never read `metadata` and a throw from an inserter leaves
 * it unchanged.
 */
/** @{ */
void
insertAllSyntheticInJson(
    json::Value& metadata,
    ReadView const&,
    std::shared_ptr<STTx const> const&,
    TxMeta const&);

void
insertAllSyntheticInJson(
    json::Value& metadata,
    JsonContext const&,
    std::shared_ptr<STTx const> const&,
    TxMeta const&);
/** @} */

}  // namespace rpc
}  // namespace xrpl
