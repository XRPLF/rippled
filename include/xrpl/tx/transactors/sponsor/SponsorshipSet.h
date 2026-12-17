#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/AccountRootEntry.h>
#include <xrpl/ledger/entries/SponsorshipEntry.h>
#include <xrpl/protocol/AccountID.h>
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
     * Creates the Sponsorship, links it into the sponsor's and sponsee's
     * directories, and charges the sponsor for any pre-funded fee and reserve.
     *
     * @param sponsorship The not-yet-existing Sponsorship entry to create. Taken by
     *     value: the caller's wrapper is not changed.
     * @param sponsorID The sponsor, who owns the Sponsorship.
     * @param sponseeID The sponsee.
     * @param sponsorAccSle The sponsor's account entry. Its owner count increases by one.
     * @param reserveSponsorAccSle The account that sponsors the reserve of the Sponsorship, if
     *     any.
     * @return tesSUCCESS on success; tecUNFUNDED if the sponsor cannot fund the
     *     FeeAmount or the reserve; tecDIR_FULL if a directory is full.
     */
    TER
    createSponsorship(
        SponsorshipEntryW sponsorship,
        AccountID const& sponsorID,
        AccountID const& sponseeID,
        AccountRootEntryW& sponsorAccSle,
        std::optional<AccountRootEntryW>& reserveSponsorAccSle);
};

}  // namespace xrpl
