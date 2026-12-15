#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/VaultEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <expected>
#include <utility>

namespace xrpl {

class VaultClawback : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit VaultClawback(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static NotTEC
    preflight(PreflightContext const& ctx);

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

private:
    /**
     * Computes the assets to recover and the shares to burn for a clawback.
     *
     * @param vault The Vault.
     * @param sleShareIssuance The MPTokenIssuance of the Vault's shares.
     * @param holder The account whose shares are burned.
     * @param clawbackAmount The requested amount, in the Vault's Asset. Zero means all of the
     * holder's shares.
     *
     * @return The pair of assets recovered and shares destroyed; tecINTERNAL if a share/asset
     * conversion fails or the amount's asset does not match the Vault's; tecHAS_OBLIGATIONS if the
     * clawback would burn every share while AssetsDeployed is non-zero; tecPATH_DRY if Number
     * arithmetic overflows; otherwise the error from clampVaultOutflow.
     */
    std::expected<std::pair<STAmount, STAmount>, TER>
    assetsToClawback(
        VaultEntryW& vault,
        SLE::ConstRef sleShareIssuance,
        AccountID const& holder,
        STAmount const& clawbackAmount);
};

}  // namespace xrpl
