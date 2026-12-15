#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/VaultEntry.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>

namespace xrpl {

class LoanManage : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit LoanManage(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    static NotTEC
    preflight(PreflightContext const& ctx);

    static TER
    preclaim(PreclaimContext const& ctx);

    /**
     * Defaults a Loan: writes off its outstanding value against the First-Loss Capital cover and
     * the Vault, and zeroes the Loan's balances. Other transactors can call it.
     *
     * @param view The view to apply the changes to.
     * @param loanSle The Loan to default.
     * @param brokerSle The Loan's LoanBroker.
     * @param vaultSle The LoanBroker's Vault. Updated in the view.
     * @param j The journal.
     *
     * @return tesSUCCESS on success; tefBAD_LEDGER or tecINTERNAL if the Vault or LoanBroker state
     * is inconsistent; otherwise the error from the Vault balance update or from sending the cover
     * to the Vault.
     */
    static TER
    defaultLoan(
        ApplyView& view,
        SLE::Ref loanSle,
        SLE::Ref brokerSle,
        VaultEntryW& vaultSle,
        beast::Journal j);

    /**
     * @brief Compute the First-Loss Capital cover amount for a defaulted Loan on a FixedPrecision
     * Vault, capped at the LoanBroker's CoverAvailable and floored so that AssetsAvailable + cover
     * is exactly on its posterior grid.
     *
     * The LoanBroker absorbs the rounding. When CoverAvailable - cover needs finer digits than the
     * broker's posterior grid, it rounds to nearest, as the broker's trust line does, so
     * CoverAvailable can move by up to half a posterior ulp more or less than the cover. When the
     * two grids differ, no cover is exact on both sides; the Vault side is kept exact.
     *
     * The one exception: when AssetsAvailable has digits finer than the 16-digit cover can carry,
     * no cover cancels them, and the balance writer rounds AssetsAvailable + cover to nearest,
     * by at most half a posterior ulp. VaultDeposit and LoanPay credits have the same limit.
     * @param loanSle The Loan being defaulted.
     * @param brokerSle The Loan's LoanBroker.
     * @param vaultSle The LoanBroker's Vault.
     * @return The cover amount, in the Vault's Asset.
     */
    static STAmount
    calculateDefaultCover(SLE::Ref loanSle, SLE::Ref brokerSle, SLE::Ref vaultSle);

    /**
     * Impairs a Loan: records the Vault's unrealized loss on it. Other transactors can call it.
     *
     * @param view The view to apply the changes to.
     * @param loanSle The Loan to impair.
     * @param vaultSle The LoanBroker's Vault. Updated in the view.
     * @param vaultAsset The Vault's Asset.
     * @param j The journal.
     *
     * @return tesSUCCESS on success; tecTOO_SOON if fixCleanup3_4_0 is enabled and the Loan is not
     * late; tecLIMIT_EXCEEDED if the unrealized loss would exceed the Vault's deployed assets;
     * otherwise the error from the Vault balance update.
     */
    static TER
    impairLoan(
        ApplyView& view,
        SLE::Ref loanSle,
        VaultEntryW& vaultSle,
        Asset const& vaultAsset,
        beast::Journal j);

    /**
     * Reverses the impairment of a Loan: clears the Vault's unrealized loss on it. Other
     * transactors can call it.
     *
     * @param view The view to apply the changes to.
     * @param loanSle The Loan to unimpair.
     * @param vaultSle The LoanBroker's Vault. Updated in the view.
     * @param vaultAsset The Vault's Asset.
     * @param j The journal.
     *
     * @return tesSUCCESS on success; otherwise the error from the Vault balance update.
     */
    [[nodiscard]] static TER
    unimpairLoan(
        ApplyView& view,
        SLE::Ref loanSle,
        VaultEntryW& vaultSle,
        Asset const& vaultAsset,
        beast::Journal j);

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
};

}  // namespace xrpl
