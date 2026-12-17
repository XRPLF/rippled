#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/CountedObject.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Rules.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STBase.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/SeqProxy.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/TxFormats.h>

#include <boost/container/flat_set.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xrpl {

enum class TxnSql : char {
    New = 'N',
    Conflict = 'C',
    Held = 'H',
    Validated = 'V',
    Included = 'I',
    Unknown = 'U',
};

class STTx final : public STObject, public CountedObject<STTx>
{
    UInt256 tid_;
    TxType txType_;

public:
    static constexpr std::size_t kMinMultiSigners = 1;
    static constexpr std::size_t kMaxMultiSigners = 32;

    STTx() = delete;
    STTx(STTx const& other) = default;
    STTx&
    operator=(STTx const& other) = delete;

    explicit STTx(SerialIter& sit);
    explicit STTx(SerialIter&& sit);
    explicit STTx(STObject&& object);

    /**
     * Constructs a transaction.
     *
     * The returned transaction will have the specified type and
     * any fields that the callback function adds to the object
     * that's passed in.
     */
    STTx(TxType type, std::function<void(STObject&)> assembler);

    // STObject functions.
    [[nodiscard]] SerializedTypeID
    getSType() const override;

    [[nodiscard]] std::string
    getFullText() const override;

    // Outer transaction functions / signature functions.
    static Blob
    getSignature(STObject const& sigObject);

    [[nodiscard]] Blob
    getSignature() const
    {
        return getSignature(*this);
    }

    [[nodiscard]] UInt256
    getSigningHash() const;

    [[nodiscard]] TxType
    getTxnType() const;

    [[nodiscard]] Blob
    getSigningPubKey() const;

    [[nodiscard]] SeqProxy
    getSeqProxy() const;

    [[nodiscard]] boost::container::flat_set<AccountID>
    getMentionedAccounts() const;

    [[nodiscard]] UInt256
    getTransactionID() const;

    [[nodiscard]] json::Value
    getJson(JsonOptions options) const override;

    [[nodiscard]] json::Value
    getJson(JsonOptions options, bool binary) const;

    /**
     * Sign the transaction as its account.
     *
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     */
    void
    sign(PublicKey const& publicKey, SecretKey const& secretKey);

    /**
     * Sign the transaction in one of its signature fields.
     *
     * The signature is bound to the role that made it, so it cannot be moved
     * into another role.
     *
     * @param publicKey The public key for signing.
     * @param secretKey The secret key for signing.
     * @param role The role signing the transaction.
     * @param rules The current ledger rules.
     */
    void
    sign(
        PublicKey const& publicKey,
        SecretKey const& secretKey,
        SignatureRole role,
        Rules const& rules);

    /**
     * Resolves a UOV account reference.
     *
     * Given the key id named by a 0xF1 reference, returns the key form
     * (0xF0 | type | key) from a ledger, or std::nullopt if that ledger
     * holds no PQPublicKey entry for it.
     */
    using PQKeyLookup = std::function<std::optional<Blob>(AccountID const&)>;

    /**
     * How checkSign() treats a UOV account reference that it cannot
     * resolve: the lookup is empty or returns std::nullopt.
     */
    enum class PQReferencePolicy : bool {
        /**
         * The signature fails: "Unknown PQ key reference."
         */
        Reject,
        /**
         * The signature is not verified and does not fail. The caller
         * verifies it later against a ledger that holds the key.
         */
        Defer,
    };

    /**
     * Which signatures checkSign() verifies.
     */
    enum class SignatureScope : bool {
        /**
         * Every signature.
         */
        All,
        /**
         * Only those whose SigningPubKey is a UOV account reference. The
         * caller holds a good verdict for the others, as preflight gives.
         */
        References,
    };

    /**
     * Check every signature of the transaction: its own, the
     * CounterpartySignature, the SponsorSignature and the BatchSigners.
     *
     * In a PQKeySet that publishes a key, a reference to that key resolves
     * to its PQPublicKey field, so the key can sign the transaction that
     * publishes it.
     *
     * @param rules The current ledger rules.
     * @param lookup Resolves UOV account references; may be empty.
     * @param policy How a reference that does not resolve is treated.
     * @param scope Which signatures are verified. The form and the order of
     *     every signer are checked in either scope.
     * @return `true` if valid signature. If invalid, the error message string.
     */
    [[nodiscard]] std::expected<void, std::string>
    checkSign(
        Rules const& rules,
        PQKeyLookup const& lookup = {},
        PQReferencePolicy policy = PQReferencePolicy::Reject,
        SignatureScope scope = SignatureScope::All) const;

    /**
     * The key ids of the UOV account references the transaction signs with.
     *
     * The SigningPubKey of the transaction, of each Signers entry, of the
     * CounterpartySignature and SponsorSignature and their Signers, and of
     * each BatchSigners entry and its Signers.
     *
     * @return The key id of each SigningPubKey that is a 0xF1 reference.
     */
    [[nodiscard]] std::vector<AccountID>
    pqKeyReferences() const;

    /**
     * The key id of the key a PQKeySet publishes.
     *
     * @return The key id of the PQPublicKey field, or std::nullopt for any
     *         other transaction or a field that is not a key form.
     */
    [[nodiscard]] std::optional<AccountID>
    publishedPQKeyID() const;

    /**
     * Check the signatures of the BatchSigners.
     *
     * @param rules The current ledger rules.
     * @param lookup Resolves UOV account references; may be empty.
     * @param policy How a reference that does not resolve is treated.
     * @param scope Which signatures are verified, as for checkSign().
     * @return `true` if valid signatures. If invalid, the error message string.
     */
    [[nodiscard]] std::expected<void, std::string>
    checkBatchSign(
        Rules const& rules,
        PQKeyLookup const& lookup = {},
        PQReferencePolicy policy = PQReferencePolicy::Reject,
        SignatureScope scope = SignatureScope::All) const;

    // SQL Functions with metadata.
    static std::string const&
    getMetaSQLInsertReplaceHeader();

    [[nodiscard]] std::string
    getMetaSQL(std::uint32_t inLedger, std::string const& escapedMetaData) const;

    [[nodiscard]] std::string
    getMetaSQL(
        Serializer rawTxn,
        std::uint32_t inLedger,
        TxnSql status,
        std::string const& escapedMetaData) const;

    /**
     * The IDs of the inner transactions of a Batch.
     */
    [[nodiscard]] std::vector<UInt256>
    getBatchTransactionIDs() const;

    /**
     * The inner transactions of a Batch, built and validated at construction.
     * Always seated for Batch STTx instances (construction throws if oversized).
     */
    [[nodiscard]] std::vector<std::shared_ptr<STTx const>> const&
    getBatchTransactions() const;

    /**
     * The account responsible for the authorization: the delegate when
     * sfDelegate is present, otherwise the account.
     */
    [[nodiscard]] AccountID
    getInitiator() const;

    [[nodiscard]] AccountID
    getFeePayerID() const;

private:
    /**
     * Check the signature.
     *
     * @param rules The current ledger rules.
     * @param sigObject Reference to object that contains the signature fields.
     *     Will be *this more often than not.
     * @param role The role that made the signature in sigObject. Determines
     *     the signing prefix, which binds the signature to that role.
     * @return `true` if valid signature. If invalid, the error message string.
     */
    [[nodiscard]] std::expected<void, std::string>
    checkSign(
        Rules const& rules,
        STObject const& sigObject,
        SignatureRole role,
        PQKeyLookup const& lookup,
        PQReferencePolicy policy,
        SignatureScope scope) const;

    [[nodiscard]] std::expected<void, std::string>
    checkSingleSign(
        Rules const& rules,
        STObject const& sigObject,
        HashPrefix prefix,
        PQKeyLookup const& lookup,
        PQReferencePolicy policy,
        SignatureScope scope) const;

    [[nodiscard]] std::expected<void, std::string>
    checkMultiSign(
        Rules const& rules,
        STObject const& sigObject,
        HashPrefix prefix,
        PQKeyLookup const& lookup,
        PQReferencePolicy policy,
        SignatureScope scope) const;

    [[nodiscard]] std::expected<void, std::string>
    checkBatchSingleSign(
        Rules const& rules,
        STObject const& batchSigner,
        std::vector<UInt256> const& txIds,
        PQKeyLookup const& lookup,
        PQReferencePolicy policy,
        SignatureScope scope) const;

    [[nodiscard]] std::expected<void, std::string>
    checkBatchMultiSign(
        Rules const& rules,
        STObject const& batchSigner,
        std::vector<UInt256> const& txIds,
        PQKeyLookup const& lookup,
        PQReferencePolicy policy,
        SignatureScope scope) const;

    void
    buildBatchTxns();

    STBase*
    copy(std::size_t n, void* buf) const override;
    STBase*
    move(std::size_t n, void* buf) override;

    friend class detail::STVar;
    std::optional<std::vector<std::shared_ptr<STTx const>>> batchTxns_;
};

bool
passesLocalChecks(STTx const& tx, std::string&);

/**
 * Sterilize a transaction.
 *
 * The transaction is serialized and then deserialized,
 * ensuring that all equivalent transactions are in canonical
 * form. This also ensures that program metadata such as
 * the transaction's digest, are all computed.
 */
std::shared_ptr<STTx const>
sterilize(STTx const& stx);

/**
 * Check whether a transaction is a pseudo-transaction
 */
bool
isPseudoTx(STObject const& tx);

namespace pq {

/**
 * Whether the transaction signs with a secp256k1 or an ed25519 key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is a secp256k1 or an ed25519 key.
 */
[[nodiscard]] bool
signsWithClassical(STTx const& tx);

/**
 * Whether the transaction signs with a dilithium key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is a dilithium key.
 */
[[nodiscard]] bool
signsWithDilithium(STTx const& tx);

/**
 * Whether the transaction signs with a falcon key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is a falcon key.
 */
[[nodiscard]] bool
signsWithFalcon(STTx const& tx);

/**
 * Whether the transaction signs with a shrincs (SHRINCS) key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is a shrincs key.
 */
[[nodiscard]] bool
signsWithShrincs(STTx const& tx);

/**
 * Whether the transaction signs with a sphincs (SLH-DSA) key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is a sphincs key.
 */
[[nodiscard]] bool
signsWithSphincs(STTx const& tx);

/**
 * Whether the transaction signs with an ml-dsa-65 key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is one.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is an ml-dsa-65 key.
 */
[[nodiscard]] bool
signsWithMLDSA65(STTx const& tx);

/**
 * Whether the transaction signs with a post-quantum key: a SigningPubKey, as
 * STTx::pqKeyReferences walks them, that is a dilithium key or a uov account
 * reference.
 * A falcon key is post-quantum too.
 * So is a shrincs key.
 * So is a sphincs key.
 * So is an ml-dsa-65 key.
 *
 * A cluster peer is known by its secp256k1 node key, which stands in for no
 * post-quantum signature, so such a transaction is checked whatever the peer.
 *
 * @param tx The transaction.
 * @return true when any of its signing keys is post-quantum.
 */
[[nodiscard]] bool
hasPostQuantumSignature(STTx const& tx);

}  // namespace pq

inline STTx::STTx(SerialIter&& sit)  // NOLINT(cppcoreguidelines-rvalue-reference-param-not-moved)
    : STTx(sit)
{
}

inline TxType
STTx::getTxnType() const
{
    return txType_;
}

inline Blob
STTx::getSigningPubKey() const
{
    return getFieldVL(sfSigningPubKey);
}

inline UInt256
STTx::getTransactionID() const
{
    return tid_;
}

}  // namespace xrpl
