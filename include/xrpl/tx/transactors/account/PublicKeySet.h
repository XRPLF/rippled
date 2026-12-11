#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

/**
 * Publishes a UOV public key in a PublishedKey entry, or deletes one.
 *
 * With KeyForm, the transaction publishes that key form, and the key
 * must sign it: either the transaction's single signer is the account
 * reference to that key, or KeySignature is the key's signature over the
 * transaction's multi-signing data for Account. With KeyID, it deletes the
 * entry of that key id, which Account must own.
 */
class PublicKeySet : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit PublicKeySet(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

    static NotTEC
    preflight(PreflightContext const& ctx);

    static NotTEC
    preflightSigValidated(PreflightContext const& ctx);

    static TER
    preclaim(PreclaimContext const& ctx);

    TER
    doApply() override;

    /**
     * Delete a PublishedKey entry and release the owner reserve of its Owner.
     *
     * @param view The view to change.
     * @param sle The entry.
     * @param j The journal.
     * @return tesSUCCESS, or the error that stopped the deletion.
     */
    [[nodiscard]] static TER
    deleteEntry(ApplyView& view, SLE::Ref sle, beast::Journal j);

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
