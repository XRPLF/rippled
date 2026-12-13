#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <array>
#include <cstdint>
#include <optional>

namespace xrpl {

class Batch : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit Batch(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    static NotTEC
    preflight(PreflightContext const& ctx);

    static NotTEC
    preflightSigValidated(PreflightContext const& ctx);

    static NotTEC
    checkSign(PreclaimContext const& ctx);

    static TER
    preclaim(PreclaimContext const& ctx);

    TER
    doApply() override;

    void
    visitInvariantEntry(bool isDelete, SLE::ConstRef before, SLE::ConstRef after) override;

    [[nodiscard]] bool
    finalizeInvariants(
        STTx const& tx,
        TER result,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) override;

    /**
     * Inner transaction types that preflight rejects before LendingProtocolV1_2.
     *
     * Once the amendment is enabled the list only matters when replaying older
     * ledgers. Remove it when LendingProtocolV1_2 is retired.
     */
    static constexpr auto kDisabledTxTypes = std::to_array<TxType>({
        ttVAULT_CREATE,
        ttVAULT_SET,
        ttVAULT_DELETE,
        ttVAULT_DEPOSIT,
        ttVAULT_WITHDRAW,
        ttVAULT_CLAWBACK,
        ttLOAN_BROKER_SET,
        ttLOAN_BROKER_DELETE,
        ttLOAN_BROKER_COVER_DEPOSIT,
        ttLOAN_BROKER_COVER_WITHDRAW,
        ttLOAN_BROKER_COVER_CLAWBACK,
        ttLOAN_SET,
        ttLOAN_DELETE,
        ttLOAN_MANAGE,
        ttLOAN_PAY,
    });

    /**
     * Managed vault transaction types, which preflight always rejects as inners.
     */
    static constexpr auto kManagedVaultTxTypes = std::to_array<TxType>({
        ttVAULT_MANAGER_SET,
        ttVAULT_TRADE,
        ttVAULT_MARK,
        ttVAULT_MANAGER_COVER,
        ttVAULT_MANAGER_CLAIM,
        ttVAULT_MANAGER_DELETE,
    });

private:
    // Skips signature verification for inner txns, so keep it private: it must
    // only be reached through Batch::checkSign.
    static NotTEC
    checkBatchSign(PreclaimContext const& ctx);

    // nullopt on overflow or oversized signer arrays.
    static std::optional<XRPAmount>
    calculateBaseFeeImpl(ReadView const& view, STTx const& tx);
};

}  // namespace xrpl
