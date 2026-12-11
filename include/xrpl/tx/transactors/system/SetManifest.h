#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/ServiceRegistry.h>
#include <xrpl/ledger/ReadView.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/XRPAmount.h>
#include <xrpl/tx/ApplyContext.h>
#include <xrpl/tx/Transactor.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl {

struct Manifest;

/**
 * Return whether empty outer signatures nominate manifest-only authority.
 *
 * @param tx The transaction to inspect.
 *
 * @return true if `tx` is a SetManifest whose SigningPubKey and TxnSignature
 *     are both present and empty.
 */
[[nodiscard]] bool
hasManifestAuthorityMarkers(STTx const& tx) noexcept;

/**
 * Return whether `tx` is a canonical SetManifest envelope checked under rules
 * without an amendment it needs: OnChainManifests, or QuantumUOV when its
 * manifest holds a uov key form.
 *
 * Such an envelope cannot verify, but the same transaction ID can verify once
 * the amendment is enabled. A bad verdict for it must not be cached against its
 * ID (checkValidity's signature flags, HashRouterFlags::BAD), and the peer that
 * relayed it must not be charged for an invalid signature. Any other SetManifest
 * can never verify, so it takes the ordinary path.
 *
 * @param tx The transaction to inspect.
 * @param rules The rules the transaction is checked under.
 * @param networkID This server's network ID.
 *
 * @return true if `tx` has the manifest authority markers and the canonical
 *     SetManifest shape, and `rules` does not enable OnChainManifests, or does
 *     not enable QuantumUOV and the manifest holds a uov key form.
 */
[[nodiscard]] bool
isSetManifestBeforeActivation(STTx const& tx, Rules const& rules, std::uint32_t networkID) noexcept;

/**
 * Return whether every outer byte has the canonical SetManifest shape.
 *
 * Account is derived from the manifest's master key and NetworkID from
 * `networkID`, this server's network. The account of a uov master key is that
 * of its 33 byte validator reference. The Fee and the Sequence are mirrored
 * from the candidate. SetManifest::checkFee tests the Fee and
 * Transactor::checkSeqProxy tests the Sequence against the applying view.
 *
 * @param tx The transaction to inspect.
 * @param networkID This server's network ID.
 *
 * @return true if `tx` serializes to the same bytes as the canonical envelope.
 */
[[nodiscard]] bool
hasCanonicalSetManifestShape(STTx const& tx, std::uint32_t networkID) noexcept;

/**
 * Return the one canonical Fee for a SetManifest carrying `manifest`.
 *
 * The Fee is `base * (100 + 10 * manifestBytes)`, where `base` is the voted
 * reference fee of the ledger the transaction is checked against, which is
 * its parent's. Every node reading the same ledger computes the same value,
 * so one manifest has one Fee per fee setting; local load never enters it.
 *
 * @param base The voted reference fee.
 * @param manifest The sfManifest object.
 *
 * @return the Fee, or nullopt when there is no canonical Fee: a zero base, or
 *     a product that overflows or is not a legal amount.
 */
[[nodiscard]] std::optional<XRPAmount>
canonicalSetManifestFee(XRPAmount base, STObject const& manifest);

/**
 * Build the transaction that publishes `manifest` on-ledger.
 *
 * A manifest transaction carries no account signature, so the whole envelope
 * is one exact transaction: Account is the manifest master key's account,
 * Sequence is `sequence`, SigningPubKey and TxnSignature are empty, NetworkID
 * is this network's, and Fee is the canonical Fee for `base`. No other field
 * is allowed. SetManifest::preflight, Transactor::checkSeqProxy and
 * SetManifest::checkFee reject anything else, and every caller that submits a
 * manifest builds it here. The transaction does not consume the sequence.
 *
 * The signatures of `manifest` are not verified here: the caller verified
 * `manifest`.
 *
 * @param manifest A parsed manifest
 * @param networkID Network the transaction is for
 * @param sequence The sfSequence of the master key's account in the open
 *     ledger the transaction is for, or 0 when that ledger has no such account
 * @param base The voted reference fee of the open ledger the Fee is priced
 *     against
 *
 * @return the transaction, or nullopt if there is no canonical Fee
 */
[[nodiscard]] std::optional<STTx>
makeSetManifestTx(
    Manifest const& manifest,
    std::uint32_t networkID,
    std::uint32_t sequence,
    XRPAmount base);

/**
 * Build the transaction that publishes the manifest in `serialized` on-ledger.
 *
 * The signatures of the manifest are not verified here: the caller holds
 * bytes that were verified.
 *
 * @param serialized The bytes of a manifest
 * @param networkID Network the transaction is for
 * @param sequence The sfSequence of the master key's account in the open
 *     ledger the transaction is for, or 0 when that ledger has no such account
 * @param base The voted reference fee of the open ledger the Fee is priced
 *     against
 * @param j Journal for the reason that the bytes do not parse
 *
 * @return the transaction, or nullopt if `serialized` does not parse as a
 *     manifest or there is no canonical Fee
 */
[[nodiscard]] std::optional<STTx>
makeSetManifestTx(
    Slice serialized,
    std::uint32_t networkID,
    std::uint32_t sequence,
    XRPAmount base,
    beast::Journal j);

/**
 * Publishes a validator manifest in the ledger (OnChainManifests).
 *
 * The transaction carries no account signature. Its authority is the
 * manifest's own master and ephemeral signatures, which checkValidity()
 * verifies. The manifest is stored twice, under keylet::manifest of the
 * master key and of the ephemeral key, and the master key's account holds
 * sfManifestID. A uov key is named in both keylets by its 33 byte validator
 * reference, and each entry holds its key form in sfMasterKeyForm or
 * sfSigningKeyForm.
 */
class SetManifest : public Transactor
{
public:
    static constexpr auto kConsequencesFactory = ConsequencesFactoryType::Normal;

    explicit SetManifest(ApplyContext& ctx) : Transactor(ctx)
    {
    }

    // Hides Transactor::checkSign; applySteps dispatches this as T::checkSign.
    static NotTEC
    checkSign(PreclaimContext const& ctx);

    // Hides Transactor::checkFee; applySteps dispatches this as T::checkFee.
    static TER
    checkFee(PreclaimContext const& ctx, XRPAmount baseFee);

    static bool
    checkExtraFeatures(PreflightContext const& ctx);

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
    // Set when a Manifest entry this transaction writes names another account.
    bool foreignManifestEntry_ = false;

    // The key of each Manifest entry this transaction inserts or changes.
    std::vector<UInt256> writtenManifests_;

    // Each Manifest entry this transaction erases: its key, and the
    // sfManifestID that it had.
    std::vector<std::pair<UInt256, std::optional<UInt256>>> erasedManifests_;

    // The number of Manifest entries this transaction creates, less the
    // number it deletes.
    std::int64_t manifestEntryChange_ = 0;

    // The change that this transaction makes to sfOwnerCount of its account.
    std::int64_t ownerCountChange_ = 0;
};

}  // namespace xrpl
