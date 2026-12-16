#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <optional>

namespace xrpl {

class SponsorshipSet : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Custom;

    explicit SponsorshipSet(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static TxConsequences
    makeTxConsequences(PreflightContext const& ctx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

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
     * Create the Sponsorship object between the sponsor and the sponsee.
     *
     * @param sponsorshipKeylet The keylet of the new Sponsorship object
     * @param sponsorID The account that sponsors
     * @param sponseeID The account that is sponsored
     * @param sponsorAccSle The sponsor's account entry. Its owner count increases by one.
     * @param reserveSponsorAccSle The account that sponsors the reserve of the new object, if any
     * @return tesSUCCESS on success, tecUNFUNDED if the fee amount or the reserve is not covered,
     *         tecDIR_FULL if an owner directory is full
     */
    TER
    createSponsorship(
        Keylet const& sponsorshipKeylet,
        AccountID const& sponsorID,
        AccountID const& sponseeID,
        AccountRootEntryW& sponsorAccSle,
        std::optional<AccountRootEntryW>& reserveSponsorAccSle);
};

}  // namespace xrpl
