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

class STLedgerEntry;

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

    /**
     * Constructs a transaction read from a closed ledger's leaf or from transaction.db.
     *
     * Takes the transaction ID from the caller instead of hashing the bytes, because a leaf
     * written under WitnessSeparation holds the transaction without its signing fields.
     *
     * @param sit The serialized transaction.
     * @param id The ID of the full transaction: the leaf key or the TransID column.
     */
    STTx(SerialIter& sit, UInt256 const& id);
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
     * Reads the PQPublicKey ledger entry of a key id.
     *
     * checkSign() calls it only until it returns, so it may refer to a view
     * that the caller holds for that call.
     *
     * @param keyID The key id that an account reference names.
     * @return The entry, or null when the ledger holds none.
     */
    using PqKeyLookup = std::function<std::shared_ptr<STLedgerEntry const>(AccountID const&)>;

    /**
     * What checkSign() verified when no signature failed.
     */
    enum class SignatureCheck : bool {
        /**
         * Every signature verified.
         */
        Verified,
        /**
         * At least one signature by an account reference was not verified,
         * because the lookup gave no entry for its key id.
         */
        Deferred,
    };

    /**
     * Check every signature of the transaction: its own, the
     * CounterpartySignature, the SponsorSignature and the BatchSigners.
     *
     * In a PQKeySet that publishes a key, a reference to that key is
     * verified with its PQPublicKey field, so the key can sign the
     * transaction that publishes it, and PQKeySignature is verified with
     * that key.
     *
     * @param rules The current ledger rules.
     * @param lookup Gives the PQPublicKey entries of account references;
     *     may be empty.
     * @return What was verified. If a signature is invalid, the error
     *     message string.
     */
    [[nodiscard]] std::expected<SignatureCheck, std::string>
    checkSign(Rules const& rules, PqKeyLookup const& lookup = {}) const;

    /**
     * The key ids of the account references the transaction signs with.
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
     * @return The key id of the PQPublicKey field when the transaction is a
     *         PQKeySet whose PQPublicKey field is a key form, else
     *         std::nullopt. It hashes no key.
     */
    [[nodiscard]] std::optional<AccountID>
    publishedPqKeyID() const;

    /**
     * What the signature helpers of one checkSign() call share: the rules,
     * the lookup, and the key that a publishing PQKeySet carries.
     */
    struct PQKeyContext;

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
     * @param sigObject Reference to object that contains the signature fields.
     *     Will be *this more often than not.
     * @param role The role that made the signature in sigObject. Determines
     *     the signing prefix, which binds the signature to that role.
     * @param keys The rules and the published keys of this check.
     * @return `true` if valid signature. If invalid, the error message string.
     */
    [[nodiscard]] std::expected<void, std::string>
    checkSign(STObject const& sigObject, SignatureRole role, PQKeyContext& keys) const;

    [[nodiscard]] std::expected<void, std::string>
    checkSingleSign(STObject const& sigObject, HashPrefix prefix, PQKeyContext& keys) const;

    [[nodiscard]] std::expected<void, std::string>
    checkMultiSign(STObject const& sigObject, HashPrefix prefix, PQKeyContext& keys) const;

    [[nodiscard]] std::expected<void, std::string>
    checkBatchSign(PQKeyContext& keys) const;

    [[nodiscard]] std::expected<void, std::string>
    checkBatchSingleSign(
        STObject const& batchSigner,
        std::vector<UInt256> const& txIds,
        PQKeyContext& keys) const;

    [[nodiscard]] std::expected<void, std::string>
    checkBatchMultiSign(
        STObject const& batchSigner,
        std::vector<UInt256> const& txIds,
        PQKeyContext& keys) const;

    // Read the fields from sit and apply the template of the transaction type. Throws on a
    // length out of range, an object terminator or an unknown type.
    void
    readFields(SerialIter& sit);

    void
    buildBatchTxns();

    // Set publishedPqKeyID_ from the PQPublicKey field. Each constructor
    // calls it after the fields are in place.
    void
    setPublishedPqKeyID();

    STBase*
    copy(std::size_t n, void* buf) const override;
    STBase*
    move(std::size_t n, void* buf) override;

    friend class detail::STVar;
    std::optional<std::vector<std::shared_ptr<STTx const>>> batchTxns_;

    // The key id of the key a PQKeySet publishes, hashed once when the
    // transaction is built. No member function changes the PQPublicKey field.
    std::optional<AccountID> publishedPqKeyID_;
};

/**
 * Whether every element of each array in an object, at any depth, is wrapped
 * in the element field its array declares.
 *
 * @param st The object to check.
 * @param reason Set to "<Array> element is <Field>." when the check fails.
 */
bool
isArrayElementOkay(STObject const& st, std::string& reason);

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

/**
 * Check whether a transaction came from a leaf written under WitnessSeparation, which leaves out
 * the top-level signing fields.
 *
 * True when the transaction has neither TxnSignature nor Signers and is neither a
 * pseudo-transaction nor a Batch inner transaction. Every other transaction that a ledger applies
 * carries one of those two fields, so the rule needs no ledger rules.
 */
bool
signaturesOmitted(STTx const& tx);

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
