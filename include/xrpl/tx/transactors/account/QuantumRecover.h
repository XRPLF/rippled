#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

namespace xrpl {

/**
 * Moves the authority of a secp256k1 or an ed25519 key over Owner to Account.
 *
 * Once QuantumSunset is enabled, no secp256k1 or ed25519 key signs a transaction. ZKProof is a
 * zero-knowledge proof that its maker knows the seed of an AccountID, which the proof names. When
 * that AccountID is Owner and the master key of Owner is not disabled, Account becomes the regular
 * key of Owner and the master key of Owner is disabled. When that AccountID is the regular key of
 * Owner, Account replaces it. The SignerList of Owner does not change.
 *
 * The proof is bound to the network, Owner, Account and the sequence of the transaction, so it
 * is of no use in another transaction. The master key of Account signs, and it is a post-quantum
 * key. The authority goes to the AccountID of Account: its master key, and a key reference to it.
 */
class QuantumRecover : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit QuantumRecover(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static NotTEC
    preflight(PreflightContext const& ctx);

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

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
