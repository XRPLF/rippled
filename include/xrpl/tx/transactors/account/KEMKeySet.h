#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ApplyView.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

/**
 * Sets, replaces or deletes the account's KEMPublicKey entry.
 *
 * With KEMPublicKey, the field must be an ML-KEM-1024 encapsulation key (1,568 bytes that
 * pass the FIPS 203 import check), else temMALFORMED; the first set takes one owner reserve.
 * Without it, the transaction deletes the entry, or returns tecNO_ENTRY when there is none.
 */
class KEMKeySet : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit KEMKeySet(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static NotTEC
    preflight(PreflightContext const& ctx);

    static TER
    preclaim(PreclaimContext const& ctx);

    TER
    doApply() override;

    /**
     * Delete a KEMPublicKey entry and release its owner reserve.
     *
     * @param view The view to change.
     * @param sle The entry.
     * @param owner The entry's Account.
     * @param j The journal.
     * @return tesSUCCESS, or the error that stopped the deletion.
     */
    [[nodiscard]] static TER
    deleteEntry(ApplyView& view, SLE::Ref sle, AccountID const& owner, beast::Journal j);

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
