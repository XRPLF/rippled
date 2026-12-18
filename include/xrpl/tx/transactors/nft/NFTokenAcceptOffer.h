#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/NFTokenOfferEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

class NFTokenAcceptOffer : public Transactor
{
private:
    TER
    pay(AccountID const& from, AccountID const& to, STAmount const& amount);

    /**
     * Executes a single accepted offer: pays the issuer's transfer fee and the other party, then
     * moves the NFT.
     *
     * @param offer The buy or sell offer that the transaction accepts.
     *
     * @return tesSUCCESS on success. Otherwise the error from the payment or the NFT transfer,
     *         such as tecINSUFFICIENT_FUNDS or tecNO_PERMISSION.
     */
    TER
    acceptOffer(NFTokenOfferEntryR const& offer);

    TER
    bridgeOffers(NFTokenOfferEntryR const& buy, NFTokenOfferEntryR const& sell);

    TER
    transferNFToken(AccountID const& buyer, AccountID const& seller, UInt256 const& nfTokenID);

public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit NFTokenAcceptOffer(ApplyContext& ctx) : Transactor(ctx)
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
};

}  // namespace xrpl
