#pragma once

#include <xrpl/beast/utility/Journal.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <memory>

namespace xrpl {

/**
 * @brief Moves a holder's EC-ElGamal confidential MPT balance to a lattice
 * balance of the same amount, with no public amount.
 *
 * Under ConfidentialTransferLattice no transaction reads a balance that
 * ConfidentialTransfer encrypted on secp256k1. This transaction replaces the
 * holder's EC key and EC ciphertexts with a lattice key and one fresh lattice
 * encryption to the holder and the issuer. The issuer sets its lattice key
 * first, with an MPTokenIssuanceSet.
 *
 * @par Cryptographic Operations:
 * - **Register proof**: the new holder key is A^T s + e with s and e binary.
 * - **Receipt**: a proof of one program (crates/migrate/guest). The program
 *   checks that the sender knows the ElGamal private key of the stored key,
 *   that the stored spending and inbox ciphertexts hold two amounts under it,
 *   and that the new encryption is an honest encryption of their sum to the
 *   new holder key and the issuer key. Its output is the binding of
 *   getMigrateBinding.
 *
 * @see ConfidentialMPTMergeInbox, MPTokenIssuanceSet
 */
class ConfidentialMPTMigrate : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit ConfidentialMPTMigrate(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

    static NotTEC
    preflight(PreflightContext const& ctx);

    static XRPAmount
    calculateBaseFee(ReadView const& view, STTx const& tx);

    static TER
    preclaim(PreclaimContext const& ctx);

    TER
    doApply() override;

    void
    visitInvariantEntry(
        bool isDelete,
        std::shared_ptr<SLE const> const& before,
        std::shared_ptr<SLE const> const& after) override;

    [[nodiscard]] bool
    finalizeInvariants(
        STTx const& tx,
        TER result,
        XRPAmount fee,
        ReadView const& view,
        beast::Journal const& j) override;
};

}  // namespace xrpl
