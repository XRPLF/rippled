#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/ledger/entries/OfferEntry.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Asset.h>
#include <xrpl/protocol/Keylet.h>
#include <xrpl/protocol/Quality.h>
#include <xrpl/protocol/STAmount.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

class PaymentSandbox;
class Sandbox;

/**
 * Transactor specialized for creating offers in the ledger.
 */
class OfferCreate : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Custom;

    /**
     * Construct a Transactor subclass that creates an offer in the ledger.
     */
    explicit OfferCreate(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static TxConsequences
    makeTxConsequences(PreflightContext const& ctx);

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    static std::uint32_t
    getFlagsMask(PreflightContext const& ctx);

    /**
     * Enforce constraints beyond those of the Transactor base class.
     */
    static NotTEC
    preflight(PreflightContext const& ctx);

    /**
     * Enforce constraints beyond those of the Transactor base class.
     */
    static TER
    preclaim(PreclaimContext const& ctx);

    /**
     * Precondition: fee collection is likely.  Attempt to create the offer.
     */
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
    std::pair<TER, bool>
    applyGuts(Sandbox& view, Sandbox& viewCancel);

    // Determine if we are authorized to hold the asset we want to get.
    static TER
    checkAcceptAsset(
        ReadView const& view,
        ApplyFlags const flags,
        AccountID const id,
        beast::Journal const j,
        Asset const& asset);

    // Use the payment flow code to perform offer crossing.
    std::pair<TER, Amounts>
    flowCross(
        PaymentSandbox& psb,
        PaymentSandbox& psbCancel,
        Amounts const& takerAmount,
        std::optional<UInt256> const& domainID);

    static std::string
    formatAmount(STAmount const& amount);

    /**
     * Make a domain offer hybrid. Set its hybrid flag, add it to the open
     * book directory, and record that directory in its AdditionalBooks.
     *
     * @param sb The sandbox that holds the open book directory.
     * @param sleOffer The new offer. It must have a DomainID.
     * @param offerIndex The key of the offer.
     * @param saTakerPays The TakerPays amount of the offer.
     * @param saTakerGets The TakerGets amount of the offer.
     * @param openRate The rate that sets the quality of the open book
     *        directory.
     * @param setDir A function that sets the fields of a new book directory.
     *
     * @return tesSUCCESS on success. tecDIR_FULL if the open book directory
     *         is full. tecINTERNAL if the offer has no DomainID.
     */
    TER
    applyHybrid(
        Sandbox& sb,
        OfferEntryW& sleOffer,
        Keylet const& offerIndex,
        STAmount const& saTakerPays,
        STAmount const& saTakerGets,
        std::uint64_t openRate,
        std::function<void(SLE::Ref, std::optional<UInt256>)> const& setDir);
};

}  // namespace xrpl
