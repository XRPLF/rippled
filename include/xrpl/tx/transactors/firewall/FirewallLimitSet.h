#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>

namespace xrpl {

/**
 * Creates, updates or deletes a firewalled account's limit on one asset, stored
 * on the entry that holds the balance.
 *
 * A change that tightens what can leave the account needs only the owner; a
 * change that loosens it needs the firewall's counterparty to countersign.
 */
class FirewallLimitSet : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit FirewallLimitSet(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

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
    // Preclaim of a FirewallLimitSet with a Destination: the destination's
    // WithdrawPreauth entry and its limits.
    static TER
    preclaimDestination(PreclaimContext const& ctx, SLE const& firewall);

    // Applies a FirewallLimitSet with a Destination to the destination's
    // WithdrawPreauth entry.
    TER
    applyDestination();
};

}  // namespace xrpl
