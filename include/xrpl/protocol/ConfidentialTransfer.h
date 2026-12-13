#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/LatticeConfidential.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STInteger.h>  // IWYU pragma: keep
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/detail/secp256k1.h>

#include <secp256k1.h>

#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <vector>

namespace xrpl {

/**
 * @brief Bundles an ElGamal public key with its associated encrypted amount.
 *
 * Used to represent a recipient in confidential transfers, containing both
 * the recipient's ElGamal public key and the ciphertext encrypting the
 * transfer amount under that key.
 */
struct ConfidentialRecipient
{
    /**
     * @brief The recipient's ElGamal public key (size=xrpl::kEcPubKeyLength).
     */
    Slice publicKey;

    /**
     * @brief The encrypted amount ciphertext
     * (size=xrpl::kEcGamalEncryptedTotalLength).
     */
    Slice encryptedAmount;
};

/**
 * @brief Holds two secp256k1 public key components representing an ElGamal
 * ciphertext (C1, C2).
 */
struct EcPair
{
    /**
     * @brief First ElGamal ciphertext component.
     */
    secp256k1_pubkey c1;

    /**
     * @brief Second ElGamal ciphertext component.
     */
    secp256k1_pubkey c2;
};

/**
 * @brief Increments the confidential balance version counter on an MPToken.
 *
 * The version counter is used to prevent replay attacks by binding proofs
 * to a specific state of the account's confidential balance. Wraps to 0
 * on overflow (defined behavior for unsigned integers).
 *
 * @param mptoken The MPToken ledger entry to update.
 */
inline void
incrementConfidentialVersion(STObject& mptoken)
{
    // Retrieve current version and increment, wrapping back to 0 at UINT32_MAX.
    // The wrap is computed explicitly rather than relying on unsigned overflow
    // of `+ 1u`, as it trips the unsigned-integer-overflow sanitizer in the UBSan CI build.
    auto const current = mptoken[~sfConfidentialBalanceVersion].valueOr(0u);
    mptoken[sfConfidentialBalanceVersion] =
        current == std::numeric_limits<std::uint32_t>::max() ? 0u : current + 1u;
}

/**
 * @brief Generates the context hash for ConfidentialMPTSend transactions.
 *
 * Creates a unique 256-bit hash that binds the zero-knowledge proofs to
 * this specific send transaction, preventing proof reuse across transactions.
 *
 * @param account     The sender's account ID.
 * @param issuanceID  The MPToken Issuance ID.
 * @param sequence    The transaction sequence number or ticket number.
 * @param destination The destination account ID.
 * @param version     The sender's confidential balance version.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getSendContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    AccountID const& destination,
    std::uint32_t version);

/**
 * @brief Generates the context hash for ConfidentialMPTClawback transactions.
 *
 * Creates a unique 256-bit hash that binds the equality proof to this
 * specific clawback transaction.
 *
 * @param account    The issuer's account ID.
 * @param issuanceID The MPToken Issuance ID.
 * @param sequence   The transaction sequence number or ticket number.
 * @param holder     The holder's account ID being clawed back from.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getClawbackContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    AccountID const& holder);

/**
 * @brief Generates the context hash for ConfidentialMPTConvert transactions.
 *
 * Creates a unique 256-bit hash that binds the Schnorr proof (for key
 * registration) to this specific convert transaction.
 *
 * @param account    The holder's account ID.
 * @param issuanceID The MPToken Issuance ID.
 * @param sequence   The transaction sequence number or a ticket number.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getConvertContextHash(AccountID const& account, UInt192 const& issuanceID, std::uint32_t sequence);

/**
 * @brief Generates the context hash for ConfidentialMPTConvertBack transactions.
 *
 * Creates a unique 256-bit hash that binds the zero-knowledge proofs to
 * this specific convert-back transaction.
 *
 * @param account    The holder's account ID.
 * @param issuanceID The MPToken Issuance ID.
 * @param sequence   The transaction sequence number or a ticket number.
 * @param version    The holder's confidential balance version.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getConvertBackContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    std::uint32_t version);

/**
 * @brief Generates the context hash of a lattice key registration proof
 * under ConfidentialTransferLattice.
 *
 * The SHA-512 half of the 50 bytes: the transaction type (2 bytes), the
 * account, the issuance ID and the sequence (4 bytes), big-endian. A proof
 * made for one account, issuance or type does not verify for another.
 *
 * @param type       ttCONFIDENTIAL_MPT_CONVERT or ttMPTOKEN_ISSUANCE_SET.
 * @param account    The account that registers the key.
 * @param issuanceID The MPToken Issuance ID.
 * @param sequence   The transaction sequence number or ticket number.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getRegisterContextHash(
    TxType type,
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence);

/**
 * @brief Generates the context hash of a refresh proof in a
 * ConfidentialMPTMergeInbox under ConfidentialTransferLattice.
 *
 * The SHA-512 half of the 54 bytes: ttCONFIDENTIAL_MPT_MERGE_INBOX (2 bytes),
 * the account, the issuance ID, the sequence and the balance version (4 bytes
 * each), big-endian.
 *
 * @param account    The holder's account ID.
 * @param issuanceID The MPToken Issuance ID.
 * @param sequence   The transaction sequence number or ticket number.
 * @param version    The holder's confidential balance version.
 * @return A 256-bit context hash unique to this transaction.
 */
UInt256
getRefreshContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    std::uint32_t version);

/**
 * @brief Parses an ElGamal ciphertext into two secp256k1 public key components.
 *
 * Breaks an encrypted amount (size=xrpl::kEcGamalEncryptedTotalLength, two
 * compressed EC points of size=xrpl::kEcCiphertextComponentLength) into
 * a pair containing (C1, C2) for use in cryptographic operations.
 *
 * @param buffer The buffer containing the compressed ciphertext
 *               (size=xrpl::kEcGamalEncryptedTotalLength).
 * @return The parsed pair (c1, c2) if successful, std::nullopt if the buffer is invalid.
 */
std::optional<EcPair>
makeEcPair(Slice const& buffer);

/**
 * @brief Serializes an EcPair into compressed form.
 *
 * Converts an EcPair (C1, C2) back into a buffer
 * (size=xrpl::kEcGamalEncryptedTotalLength) containing two compressed EC
 * points (size=xrpl::kEcCiphertextComponentLength each).
 *
 * @param pair The EcPair to serialize.
 * @return The buffer (size=xrpl::kEcGamalEncryptedTotalLength), or std::nullopt
 *         if serialization fails.
 */
std::optional<Buffer>
serializeEcPair(EcPair const& pair);

/**
 * @brief Verifies that a buffer contains two valid, parsable EC public keys.
 *
 * @param buffer The input buffer containing two concatenated components.
 * @return true if both components can be parsed successfully, false otherwise.
 */
bool
isValidCiphertext(Slice const& buffer);

/**
 * @brief Verifies that a buffer contains a valid, parsable compressed EC point.
 *
 * Can be used to validate both compressed public keys and Pedersen commitments.
 * Fails early if the prefix byte is not 0x02 or 0x03.
 *
 * @param buffer The input buffer containing a compressed EC point
 *               (size=xrpl::kCompressedEcPointLength).
 * @return true if the point can be parsed successfully, false otherwise.
 */
bool
isValidCompressedECPoint(Slice const& buffer);

/**
 * @brief Homomorphically adds two ElGamal ciphertexts.
 *
 * Uses the additive homomorphic property of ElGamal encryption to compute
 * Enc(a + b) from Enc(a) and Enc(b) without decryption.
 *
 * @param a The first ciphertext (size=xrpl::kEcGamalEncryptedTotalLength).
 * @param b The second ciphertext (size=xrpl::kEcGamalEncryptedTotalLength).
 * @return The resulting ciphertext Enc(a + b), or std::nullopt on failure.
 */
std::optional<Buffer>
homomorphicAdd(Slice const& a, Slice const& b);

/**
 * @brief Homomorphically subtracts two ElGamal ciphertexts.
 *
 * Uses the additive homomorphic property of ElGamal encryption to compute
 * Enc(a - b) from Enc(a) and Enc(b) without decryption.
 *
 * @param a The minuend ciphertext (size=xrpl::kEcGamalEncryptedTotalLength).
 * @param b The subtrahend ciphertext (size=xrpl::kEcGamalEncryptedTotalLength).
 * @return The resulting ciphertext Enc(a - b), or std::nullopt on failure.
 */
std::optional<Buffer>
homomorphicSubtract(Slice const& a, Slice const& b);

/**
 * @brief Re-randomizes an ElGamal ciphertext without changing its plaintext.
 *
 * Adds Enc(0; randomness) under the supplied public key to the ciphertext.
 * This is used when a public, deterministic scalar must perturb ciphertext
 * randomness while preserving ledger reproducibility.
 *
 * @param ciphertext The ciphertext to re-randomize
 *                   (size=xrpl::kEcGamalEncryptedTotalLength).
 * @param pubKeySlice The ElGamal public key matching the ciphertext recipient.
 * @param randomness The scalar used as zero-encryption randomness
 *                   (size=xrpl::kEcScalarLength).
 * @return The re-randomized ciphertext, or std::nullopt on failure.
 */
std::optional<Buffer>
rerandomizeCiphertext(Slice const& ciphertext, Slice const& pubKeySlice, Slice const& randomness);

/**
 * @brief Encrypts an amount using ElGamal encryption.
 *
 * Produces a ciphertext C = (C1, C2) where C1 = r*G and C2 = m*G + r*Pk,
 * using the provided blinding factor r.
 *
 * @param amt            The plaintext amount to encrypt.
 * @param pubKeySlice    The recipient's ElGamal public key (size=xrpl::kEcPubKeyLength).
 * @param blindingFactor The randomness used as blinding factor r
 *                       (size=xrpl::ecBlindingFactorLength).
 * @return The ciphertext (size=xrpl::kEcGamalEncryptedTotalLength), or std::nullopt on failure.
 */
std::optional<Buffer>
encryptAmount(uint64_t const amt, Slice const& pubKeySlice, Slice const& blindingFactor);

/**
 * @brief Generates the canonical zero encryption for a specific MPToken.
 *
 * Creates a deterministic encryption of zero that is unique to the account
 * and MPT issuance. Used to initialize confidential balance fields.
 *
 * @param pubKeySlice The holder's ElGamal public key (size=xrpl::kEcPubKeyLength).
 * @param account     The account ID of the token holder.
 * @param mptId       The MPToken Issuance ID.
 * @return The canonical zero ciphertext (size=xrpl::kEcGamalEncryptedTotalLength), or std::nullopt
 * on failure.
 */
std::optional<Buffer>
encryptCanonicalZeroAmount(Slice const& pubKeySlice, AccountID const& account, MPTID const& mptId);

/**
 * @brief Verifies a Schnorr proof of knowledge of an ElGamal private key.
 *
 * Proves that the submitter knows the secret key corresponding to the
 * provided public key, without revealing the secret key itself.
 *
 * @param pubKeySlice The ElGamal public key (size=xrpl::kEcPubKeyLength).
 * @param proofSlice  The Schnorr proof (size=xrpl::ecSchnorrProofLength).
 * @param contextHash The 256-bit context hash binding the proof.
 * @return tesSUCCESS if valid, or an error code otherwise.
 */
TER
verifySchnorrProof(Slice const& pubKeySlice, Slice const& proofSlice, UInt256 const& contextHash);

/**
 * @brief Validates the format of encrypted amount fields in a transaction.
 *
 * Checks that all ciphertext fields in the transaction object have the
 * correct length and contain valid EC points. This function is only used
 * by ConfidentialMPTConvert and ConfidentialMPTConvertBack transactions.
 *
 * @param object The transaction object containing encrypted amount fields.
 * @return tesSUCCESS if all formats are valid, temMALFORMED if required fields
 *         are missing, or temBAD_CIPHERTEXT if format validation fails.
 */
NotTEC
checkEncryptedAmountFormat(STObject const& object);

/**
 * @brief Checks that every field of a list is present.
 *
 * @param object The transaction object.
 * @param fields The fields.
 * @return tesSUCCESS, or temMALFORMED when one is absent.
 */
NotTEC
requireFields(STObject const& object, std::initializer_list<SField const*> fields);

/**
 * @brief Checks that no field of a list is present.
 *
 * @param object The transaction object.
 * @param fields The fields.
 * @return tesSUCCESS, or temMALFORMED when one is present.
 */
NotTEC
refuseFields(STObject const& object, std::initializer_list<SField const*> fields);

/**
 * @brief Reads a lattice public key from a field, under
 * ConfidentialTransferLattice.
 *
 * @param object The ledger entry or transaction.
 * @param field  The key field.
 * @return The key, or nothing when the field is absent or does not decode.
 */
std::optional<lattice::PublicKey>
readLatticeKey(STObject const& object, SF_VL const& field);

/**
 * @brief Reads a lattice ciphertext from a field, under
 * ConfidentialTransferLattice.
 *
 * @param object The ledger entry.
 * @param field  The encrypted balance field.
 * @return The ciphertext, or nothing when the field is absent or does not
 *         decode.
 */
std::optional<lattice::Ciphertext>
readLatticeCiphertext(STObject const& object, SF_VL const& field);

/**
 * @brief Reads a lattice encryption from the fields that carry it, under
 * ConfidentialTransferLattice.
 *
 * @param object The transaction.
 * @param fields The fields in order: the first holds c and the first part,
 *               each other field one part.
 * @return The encryption with one part a field, or nothing when the joined
 *         fields do not decode.
 */
std::optional<lattice::Encryption>
readLatticeEncryption(STObject const& object, std::initializer_list<SF_VL const*> fields);

/**
 * @brief Writes a lattice ciphertext to a field.
 *
 * @param object     The ledger entry.
 * @param field      The encrypted balance field.
 * @param ciphertext The ciphertext.
 */
void
writeLatticeCiphertext(STObject& object, SF_VL const& field, lattice::Ciphertext const& ciphertext);

/**
 * @brief Checks that a lattice proof is 1 to kLatticeMaxProofLength bytes.
 *
 * @param proof The proof.
 * @return true when its length is in range.
 */
bool
isLatticeProofLength(Slice const& proof);

/**
 * @brief Checks whether a holder's issuer mirror is encrypted under the
 * issuance's currently registered issuer key.
 *
 * Verifies that the holder's issuer mirror epoch matches the active issuer key
 * epoch on the issuance. An absent mirror epoch defaults to epoch 0. A holder without an issuer
 * mirror is considered stale, as there is no key anchor for future re-encryptions.
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger object.
 * @return true if the MPToken's issuer mirror is current. false if stale.
 */
[[nodiscard]] bool
isIssuerMirrorCurrent(SLE const& issuance, SLE const& mptoken);

/**
 * @brief Checks whether a holder's auditor mirror is encrypted under the
 * issuance's currently registered auditor key.
 *
 * Verifies that the holder's auditor mirror epoch matches the active auditor key
 * epoch on the issuance. An absent mirror epoch defaults to epoch 0. An issuance
 * without an auditor key requires no auditor mirror and is considered current.
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger object.
 * @return true if the auditor mirror is current or not required.
 */
[[nodiscard]] bool
isAuditorMirrorCurrent(SLE const& issuance, SLE const& mptoken);

/**
 * @brief Checks whether each mirror a holder is required to have is encrypted
 * under the issuance's currently registered ElGamal keys.
 *
 * Verifies that both the issuer mirror and the auditor mirror (if required)
 * are current. This serves as a combined check, ensuring all necessary
 * holder mirror epochs match the active key epochs on the issuance.
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger object.
 * @return true if the required mirrors are current.
 */
[[nodiscard]] bool
areMirrorsCurrent(SLE const& issuance, SLE const& mptoken);

/**
 * @brief Set the holder's issuer mirror epoch, and the issuer mirror key, to match the issuance's
 * current key.
 *
 * Call this after writing the issuer mirror ciphertext under the issuance's
 * currently registered issuer key, so that the mirror reads as current afterwards.
 * Also records sfIssuerMirrorEncryptionKey as the issuance's current issuer key
 * (both fields stay absent at epoch 0, where the original issuer key applies).
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger entry to update.
 */
void
setIssuerMirrorCurrent(SLE const& issuance, SLE& mptoken);

/**
 * @brief Set the holder's auditor mirror epoch to match the issuance's current auditor key epoch.
 *
 * Call this after writing the auditor mirror ciphertext under the issuance's
 * currently registered auditor key. Does nothing when the holder has no auditor mirror.
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger entry to update.
 */
void
setAuditorMirrorEpoch(SLE const& issuance, SLE& mptoken);

/**
 * @brief Set the holder's MPToken mirror epochs, and the issuer mirror key, to match the issuance's
 * current keys.
 *
 * Call this after writing mirror ciphertexts under the issuance's currently
 * registered keys, so that the mirrors read as current afterwards. Also records
 * sfIssuerMirrorEncryptionKey via setIssuerMirrorCurrent.
 *
 * @param issuance The MPTokenIssuance ledger object.
 * @param mptoken  The holder's MPToken ledger entry to update.
 */
void
setMirrorsCurrent(SLE const& issuance, SLE& mptoken);

/**
 * @brief Verifies revealed amount encryptions for all recipients.
 *
 * Validates that the same amount was correctly encrypted for the holder,
 * issuer, and optionally the auditor using their respective public keys.
 *
 * @param amount         The revealed plaintext amount.
 * @param blindingFactor The blinding factor used in all encryptions
 *                       (size=xrpl::ecBlindingFactorLength).
 * @param holder         The holder's public key and encrypted amount.
 * @param issuer         The issuer's public key and encrypted amount.
 * @param auditor        Optional auditor's public key and encrypted amount.
 * @return tesSUCCESS if all encryptions are valid, or an error code otherwise.
 */
TER
verifyRevealedAmount(
    uint64_t const amount,
    Slice const& blindingFactor,
    ConfidentialRecipient const& holder,
    ConfidentialRecipient const& issuer,
    std::optional<ConfidentialRecipient> const& auditor);

/**
 * @brief Returns the number of recipients in a confidential transfer.
 *
 * Returns 4 if an auditor is present (sender, destination, issuer, auditor),
 * or 3 if no auditor (sender, destination, issuer).
 *
 * @param hasAuditor Whether the issuance has an auditor configured.
 * @return The number of recipients (3 or 4).
 */
constexpr uint8_t
getConfidentialRecipientCount(bool hasAuditor)
{
    return hasAuditor ? 4 : 3;
}

/**
 * @brief Verifies a compact sigma clawback proof.
 *
 * Proves that the issuer knows the exact amount encrypted in the holder's
 * balance ciphertext. Used in ConfidentialMPTClawback to verify the issuer
 * can decrypt the balance using their private key.
 *
 * @param amount      The revealed plaintext amount.
 * @param proof       The zero-knowledge proof bytes (ecClawbackProofLength).
 * @param pubKeySlice The issuer's ElGamal public key (kEcPubKeyLength bytes).
 * @param ciphertext  The issuer's encrypted balance on the holder's account
 *                    (kEcGamalEncryptedTotalLength bytes).
 * @param contextHash The 256-bit context hash binding the proof.
 * @return tesSUCCESS if the proof is valid, or an error code otherwise.
 */
TER
verifyClawbackProof(
    uint64_t const amount,
    Slice const& proof,
    Slice const& pubKeySlice,
    Slice const& ciphertext,
    UInt256 const& contextHash);

/**
 * @brief Generates a cryptographically secure blinding factor
 * (size=xrpl::kEcBlindingFactorLength).
 *
 * Produces random bytes suitable for use as an ElGamal blinding factor
 * or Pedersen commitment randomness.
 *
 * @return A buffer containing the random blinding factor
 *         (size=xrpl::kEcBlindingFactorLength).
 */
Buffer
generateBlindingFactor();

/**
 * @brief Verifies all zero-knowledge proofs for a ConfidentialMPTSend transaction.
 *
 * This function calls mpt_verify_send_proof API in the mpt-crypto utility lib, which verifies the
 * equality proof, amount linkage, balance linkage, and range proof.
 * Equality proof: Proves the same value is encrypted for the sender, receiver, issuer, and auditor.
 * Amount linkage: Proves the send amount matches the amount Pedersen commitment.
 * Balance linkage: Proves the sender's balance matches the balance Pedersen
 * commitment.
 * Range proof: Proves the amount and the remaining balance are within range [0, 2^64-1].
 *
 * @param proof             The full proof blob.
 * @param sender            The sender's public key and encrypted amount.
 * @param destination       The destination's public key and encrypted amount.
 * @param issuer            The issuer's public key and encrypted amount.
 * @param auditor           The auditor's public key and encrypted amount if present.
 * @param spendingBalance   The sender's current spending balance ciphertext.
 * @param amountCommitment  The Pedersen commitment to the send amount.
 * @param balanceCommitment The Pedersen commitment to the sender's balance.
 * @param contextHash       The context hash binding the proof.
 * @return tesSUCCESS if all proofs are valid, or an error code otherwise.
 */
TER
verifySendProof(
    Slice const& proof,
    ConfidentialRecipient const& sender,
    ConfidentialRecipient const& destination,
    ConfidentialRecipient const& issuer,
    std::optional<ConfidentialRecipient> const& auditor,
    Slice const& spendingBalance,
    Slice const& amountCommitment,
    Slice const& balanceCommitment,
    UInt256 const& contextHash);

/**
 * @brief Verifies all zero-knowledge proofs for a ConfidentialMPTConvertBack transaction.
 *
 * This function calls mpt_verify_convert_back_proof API in the mpt-crypto utility lib, which
 * verifies the balance linkage proof and range proof. Balance linkage proof: proves the balance
 * commitment matches the spending ciphertext. Range proof: proves the remaining balance after
 * convert back is within range [0, 2^64-1].
 *
 * @param proof             The full proof blob.
 * @param pubKeySlice       The holder's public key.
 * @param spendingBalance   The holder's spending balance ciphertext.
 * @param balanceCommitment The Pedersen commitment to the balance.
 * @param amount            The amount being converted back to public.
 * @param contextHash       The context hash binding the proof.
 * @return tesSUCCESS if all proofs are valid, or an error code otherwise.
 */
TER
verifyConvertBackProof(
    Slice const& proof,
    Slice const& pubKeySlice,
    Slice const& spendingBalance,
    Slice const& balanceCommitment,
    uint64_t amount,
    UInt256 const& contextHash);

/**
 * @brief Generates the context hash for a BallotCastVote transaction.
 *
 * Binds the cast's range proof to this specific transaction, preventing
 * proof reuse across ballots or accounts.
 *
 * @param account  The voter's account ID.
 * @param ballotID The target ballot's ledger index.
 * @param sequence The transaction sequence number or ticket number.
 * @return A 256-bit context hash unique to this cast.
 */
UInt256
getBallotCastContextHash(AccountID const& account, UInt256 const& ballotID, std::uint32_t sequence);

/**
 * @brief Generates the context hash for a BallotFinalize transaction.
 *
 * Binds each per-option decryption-correctness proof to this specific
 * finalize transaction.
 *
 * @param account  The tally authority's account ID.
 * @param ballotID The target ballot's ledger index.
 * @param sequence The transaction sequence number or ticket number.
 * @return A 256-bit context hash unique to this finalize.
 */
UInt256
getBallotFinalizeContextHash(
    AccountID const& account,
    UInt256 const& ballotID,
    std::uint32_t sequence);

/**
 * @brief Verifies an aggregated Bulletproof range proof over ballot option
 * commitments.
 *
 * Proves that every one of the N per-option values committed in
 * @p commitments lies in the non-negative range, so a vote cannot subtract
 * weight from a disliked option. Thin wrapper over
 * mpt_verify_aggregated_bulletproof.
 *
 * @param proof       The serialized aggregated Bulletproof.
 * @param commitments One 33-byte Pedersen commitment per option.
 * @param contextHash The 256-bit context hash binding the proof.
 * @return tesSUCCESS if the proof is valid, or an error code otherwise.
 */
TER
verifyBallotRangeProof(
    Slice const& proof,
    std::vector<Slice> const& commitments,
    UInt256 const& contextHash);

/**
 * @brief Verifies the ciphertext-commitment linkage for one ballot option.
 *
 * Proves that the option's ElGamal ciphertext(s) encrypt the same value that
 * its Pedersen commitment commits to, and that every mirror ciphertext (tally,
 * optional auditor, optional voter) encrypts that same value under shared
 * randomness. Combined with the aggregated range proof over the commitment,
 * this pins the tally update to a non-negative value the voter cannot forge —
 * the verifiable-encryption guarantee a vote needs because it encrypts under
 * the tally key, which the voter does not own.
 *
 * Wraps secp256k1_compact_standard_verify. The balance-linkage terms of that
 * relation are neutralized with a canonical witness (sk_A = 1, rho_b = 1), so
 * pk_A = G, PC_b = H and B1 = B2 = G are reconstructed identically here and by
 * the prover, and only the 192-byte proof is carried on the wire.
 *
 * @param pubKeys     The n mirror public keys, tally key first (33 bytes each).
 * @param c1          The shared ElGamal C1 component (33 bytes).
 * @param c2PerKey    The n ElGamal C2 components, one per mirror key (33 bytes).
 * @param commitment  The option's Pedersen commitment PC_m (33 bytes).
 * @param proof       The 192-byte compact sigma linkage proof.
 * @param contextHash The 256-bit context hash binding the proof.
 * @return tesSUCCESS if the linkage holds, or an error code otherwise.
 */
TER
verifyBallotVoteLinkage(
    std::vector<Slice> const& pubKeys,
    Slice const& c1,
    std::vector<Slice> const& c2PerKey,
    Slice const& commitment,
    Slice const& proof,
    UInt256 const& contextHash);

}  // namespace xrpl
