#include <xrpl/protocol/ConfidentialTransfer.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/LatticeConfidential.h>
#include <xrpl/protocol/LedgerFormats.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STBlob.h>
#include <xrpl/protocol/STLedgerEntry.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TER.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/digest.h>

#include <openssl/rand.h>
#include <utility/mpt_utility.h>

#include <mpt_protocol.h>
#include <secp256k1.h>
#include <secp256k1_mpt.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <vector>

namespace xrpl {
namespace {

account_id
toAccountId(AccountID const& account)
{
    account_id res;
    std::memcpy(res.bytes, account.data(), kMPT_ACCOUNT_ID_SIZE);
    return res;
}

mpt_issuance_id
toIssuanceId(UInt192 const& issuance)
{
    mpt_issuance_id res;
    std::memcpy(res.bytes, issuance.data(), kMPT_ISSUANCE_ID_SIZE);
    return res;
}

/**
 * @brief Pack a ConfidentialRecipient (public key + ElGamal ciphertext) into the
 * secp256k1-mpt participant struct. Callers MUST have already validated that
 * r.publicKey.size() == kEcPubKeyLength and
 * r.encryptedAmount.size() == kEcGamalEncryptedTotalLength;
 */
mpt_confidential_participant
toParticipant(ConfidentialRecipient const& r)
{
    mpt_confidential_participant p{};
    std::memcpy(p.pubkey, r.publicKey.data(), kEcPubKeyLength);
    std::memcpy(p.ciphertext, r.encryptedAmount.data(), kEcGamalEncryptedTotalLength);
    return p;
}

}  // namespace

UInt256
getSendContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    AccountID const& destination,
    std::uint32_t version)
{
    UInt256 result;
    mpt_get_send_context_hash(
        toAccountId(account),
        toIssuanceId(issuanceID),
        sequence,
        toAccountId(destination),
        version,
        result.data());
    return result;
}

UInt256
getClawbackContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    AccountID const& holder)
{
    UInt256 result;
    mpt_get_clawback_context_hash(
        toAccountId(account),
        toIssuanceId(issuanceID),
        sequence,
        toAccountId(holder),
        result.data());
    return result;
}

UInt256
getConvertContextHash(AccountID const& account, UInt192 const& issuanceID, std::uint32_t sequence)
{
    UInt256 result;
    mpt_get_convert_context_hash(
        toAccountId(account), toIssuanceId(issuanceID), sequence, result.data());
    return result;
}

UInt256
getRegisterContextHash(
    TxType type,
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence)
{
    Serializer s(50);
    s.add16(safeCast<std::uint16_t>(type));
    s.addBitString(account);
    s.addBitString(issuanceID);
    s.add32(sequence);
    return sha512Half(s.slice());
}

UInt256
getRefreshContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    std::uint32_t version)
{
    Serializer s(54);
    s.add16(safeCast<std::uint16_t>(ttCONFIDENTIAL_MPT_MERGE_INBOX));
    s.addBitString(account);
    s.addBitString(issuanceID);
    s.add32(sequence);
    s.add32(version);
    return sha512Half(s.slice());
}

UInt256
getConvertBackContextHash(
    AccountID const& account,
    UInt192 const& issuanceID,
    std::uint32_t sequence,
    std::uint32_t version)
{
    UInt256 result;
    mpt_get_convert_back_context_hash(
        toAccountId(account), toIssuanceId(issuanceID), sequence, version, result.data());
    return result;
}

std::optional<EcPair>
makeEcPair(Slice const& buffer)
{
    if (buffer.length() != 2 * kEcCiphertextComponentLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::makeEcPair : callers must pre-validate ciphertext length");
        return std::nullopt;
        // LCOV_EXCL_STOP
    }

    auto const parsePubKey = [](Slice const& slice, secp256k1_pubkey& out) {
        return secp256k1_ec_pubkey_parse(secp256k1Context(), &out, slice.data(), slice.length());
    };

    Slice const s1{buffer.data(), kEcCiphertextComponentLength};
    Slice const s2{buffer.data() + kEcCiphertextComponentLength, kEcCiphertextComponentLength};

    EcPair pair{};
    if (parsePubKey(s1, pair.c1) != 1 || parsePubKey(s2, pair.c2) != 1)
        return std::nullopt;

    return pair;
}

std::optional<Buffer>
serializeEcPair(EcPair const& pair)
{
    auto const serializePubKey = [](secp256k1_pubkey const& pub, unsigned char* out) {
        size_t outLen = kEcCiphertextComponentLength;  // 33 bytes
        auto const ret = secp256k1_ec_pubkey_serialize(
            secp256k1Context(), out, &outLen, &pub, SECP256K1_EC_COMPRESSED);
        return ret == 1 && outLen == kEcCiphertextComponentLength;
    };

    Buffer buffer(kEcGamalEncryptedTotalLength);
    auto const ptr = buffer.data();
    bool const res1 = serializePubKey(pair.c1, ptr);
    bool const res2 = serializePubKey(pair.c2, ptr + kEcCiphertextComponentLength);

    if (!res1 || !res2)
        return std::nullopt;

    return buffer;
}

bool
isValidCiphertext(Slice const& buffer)
{
    return makeEcPair(buffer).has_value();
}

bool
isValidCompressedECPoint(Slice const& buffer)
{
    if (buffer.size() != kCompressedEcPointLength)
        return false;

    // Compressed EC points must start with 0x02 or 0x03
    if (buffer[0] != kEcCompressedPrefixEvenY && buffer[0] != kEcCompressedPrefixOddY)
        return false;

    secp256k1_pubkey point;
    return secp256k1_ec_pubkey_parse(secp256k1Context(), &point, buffer.data(), buffer.size()) == 1;
}

std::optional<Buffer>
homomorphicAdd(Slice const& a, Slice const& b)
{
    if (a.length() != kEcGamalEncryptedTotalLength || b.length() != kEcGamalEncryptedTotalLength)
        return std::nullopt;

    auto const pairA = makeEcPair(a);
    auto const pairB = makeEcPair(b);

    if (!pairA || !pairB)
        return std::nullopt;

    EcPair sum{};
    if (auto const res = secp256k1_elgamal_add(
            secp256k1Context(), &sum.c1, &sum.c2, &pairA->c1, &pairA->c2, &pairB->c1, &pairB->c2);
        res != 1)
    {
        return std::nullopt;
    }

    return serializeEcPair(sum);
}

std::optional<Buffer>
homomorphicSubtract(Slice const& a, Slice const& b)
{
    if (a.length() != kEcGamalEncryptedTotalLength || b.length() != kEcGamalEncryptedTotalLength)
        return std::nullopt;

    auto const pairA = makeEcPair(a);
    auto const pairB = makeEcPair(b);

    if (!pairA || !pairB)
        return std::nullopt;

    EcPair diff{};
    if (auto const res = secp256k1_elgamal_subtract(
            secp256k1Context(), &diff.c1, &diff.c2, &pairA->c1, &pairA->c2, &pairB->c1, &pairB->c2);
        res != 1)
    {
        return std::nullopt;
    }

    return serializeEcPair(diff);
}

std::optional<Buffer>
rerandomizeCiphertext(Slice const& ciphertext, Slice const& pubKeySlice, Slice const& randomness)
{
    auto zero = encryptAmount(0, pubKeySlice, randomness);
    if (!zero)
        return std::nullopt;

    return homomorphicAdd(ciphertext, *zero);
}

Buffer
generateBlindingFactor()
{
    unsigned char blindingFactor[kEcBlindingFactorLength];

    // todo: might need to be updated using another RNG
    if (RAND_bytes(blindingFactor, kEcBlindingFactorLength) != 1)
        Throw<std::runtime_error>("Failed to generate random number");

    return Buffer(blindingFactor, kEcBlindingFactorLength);
}

std::optional<Buffer>
encryptAmount(uint64_t const amt, Slice const& pubKeySlice, Slice const& blindingFactor)
{
    if (blindingFactor.size() != kEcBlindingFactorLength || pubKeySlice.size() != kEcPubKeyLength)
        return std::nullopt;

    Buffer out(kEcGamalEncryptedTotalLength);
    if (mpt_encrypt_amount(amt, pubKeySlice.data(), blindingFactor.data(), out.data()) != 0)
        return std::nullopt;

    return out;
}

std::optional<Buffer>
encryptCanonicalZeroAmount(Slice const& pubKeySlice, AccountID const& account, MPTID const& mptId)
{
    if (pubKeySlice.size() != kEcPubKeyLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::encryptCanonicalZeroAmount : callers must pre-validate public key length");
        return std::nullopt;
        // LCOV_EXCL_STOP
    }

    EcPair pair{};
    secp256k1_pubkey pubKey;
    if (auto const res = secp256k1_ec_pubkey_parse(
            secp256k1Context(), &pubKey, pubKeySlice.data(), kEcPubKeyLength);
        res != 1)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::encryptCanonicalZeroAmount : public key read from the ledger must already be "
            "valid");
        return std::nullopt;
        // LCOV_EXCL_STOP
    }

    if (auto const res = generate_canonical_encrypted_zero(
            secp256k1Context(), &pair.c1, &pair.c2, &pubKey, account.data(), mptId.data());
        res != 1)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::encryptCanonicalZeroAmount : canonical zero generation cannot fail for a "
            "valid public key");
        return std::nullopt;
        // LCOV_EXCL_STOP
    }

    return serializeEcPair(pair);
}

TER
verifyRevealedAmount(
    uint64_t const amount,
    Slice const& blindingFactor,
    ConfidentialRecipient const& holder,
    ConfidentialRecipient const& issuer,
    std::optional<ConfidentialRecipient> const& auditor)
{
    if (blindingFactor.size() != kEcBlindingFactorLength ||
        holder.publicKey.size() != kEcPubKeyLength ||
        holder.encryptedAmount.size() != kEcGamalEncryptedTotalLength ||
        issuer.publicKey.size() != kEcPubKeyLength ||
        issuer.encryptedAmount.size() != kEcGamalEncryptedTotalLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::verifyRevealedAmount : callers must pre-validate holder/issuer field lengths");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    auto const holderP = toParticipant(holder);
    auto const issuerP = toParticipant(issuer);
    mpt_confidential_participant auditorP{};
    mpt_confidential_participant const* auditorPtr = nullptr;
    if (auditor)
    {
        if (auditor->publicKey.size() != kEcPubKeyLength ||
            auditor->encryptedAmount.size() != kEcGamalEncryptedTotalLength)
        {
            // LCOV_EXCL_START
            UNREACHABLE(
                "xrpl::verifyRevealedAmount : callers must pre-validate auditor field lengths");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }
        auditorP = toParticipant(*auditor);
        auditorPtr = &auditorP;
    }

    if (mpt_verify_revealed_amount(amount, blindingFactor.data(), &holderP, &issuerP, auditorPtr) !=
        0)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

NotTEC
checkEncryptedAmountFormat(STObject const& object)
{
    // Current usage of this function is only for ConfidentialMPTConvert and
    // ConfidentialMPTConvertBack transactions, which already enforce that these fields
    // are present.
    if (!object.isFieldPresent(sfHolderEncryptedAmount) ||
        !object.isFieldPresent(sfIssuerEncryptedAmount))
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::checkEncryptedAmountFormat : callers already enforce that these fields are "
            "present");
        return temMALFORMED;
        // LCOV_EXCL_STOP
    }

    if (object[sfHolderEncryptedAmount].length() != kEcGamalEncryptedTotalLength ||
        object[sfIssuerEncryptedAmount].length() != kEcGamalEncryptedTotalLength)
    {
        return temBAD_CIPHERTEXT;
    }

    bool const hasAuditor = object.isFieldPresent(sfAuditorEncryptedAmount);
    if (hasAuditor && object[sfAuditorEncryptedAmount].length() != kEcGamalEncryptedTotalLength)
        return temBAD_CIPHERTEXT;

    if (!isValidCiphertext(object[sfHolderEncryptedAmount]) ||
        !isValidCiphertext(object[sfIssuerEncryptedAmount]))
    {
        return temBAD_CIPHERTEXT;
    }

    if (hasAuditor && !isValidCiphertext(object[sfAuditorEncryptedAmount]))
        return temBAD_CIPHERTEXT;

    return tesSUCCESS;
}

NotTEC
requireFields(STObject const& object, std::initializer_list<SField const*> fields)
{
    for (auto const* field : fields)
    {
        if (!object.isFieldPresent(*field))
            return temMALFORMED;
    }
    return tesSUCCESS;
}

NotTEC
refuseFields(STObject const& object, std::initializer_list<SField const*> fields)
{
    for (auto const* field : fields)
    {
        if (object.isFieldPresent(*field))
            return temMALFORMED;
    }
    return tesSUCCESS;
}

std::optional<lattice::PublicKey>
readLatticeKey(STObject const& object, SF_VL const& field)
{
    if (!object.isFieldPresent(field))
        return std::nullopt;
    return lattice::decodePublicKey(object[field]);
}

std::optional<lattice::Ciphertext>
readLatticeCiphertext(STObject const& object, SF_VL const& field)
{
    if (!object.isFieldPresent(field))
        return std::nullopt;
    return lattice::decodeCiphertext(object[field]);
}

std::optional<lattice::Encryption>
readLatticeEncryption(STObject const& object, std::initializer_list<SF_VL const*> fields)
{
    std::vector<std::uint8_t> joined;
    for (auto const* field : fields)
    {
        auto const data = object.getFieldVL(*field);
        joined.insert(joined.end(), data.begin(), data.end());
    }
    return lattice::decodeEncryption(makeSlice(joined), fields.size());
}

void
writeLatticeCiphertext(STObject& object, SF_VL const& field, lattice::Ciphertext const& ciphertext)
{
    object[field] = lattice::encode(ciphertext);
}

bool
isLatticeProofLength(Slice const& proof)
{
    return !proof.empty() && proof.size() <= kLatticeMaxProofLength;
}

bool
isIssuerMirrorCurrent(SLE const& issuance, SLE const& mptoken)
{
    XRPL_ASSERT(
        issuance.getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::isIssuerMirrorCurrent : issuance MPTokenIssuance object");
    XRPL_ASSERT(
        mptoken.getType() == ltMPTOKEN, "xrpl::isIssuerMirrorCurrent : mptoken MPToken object");

    return mptoken.isFieldPresent(sfIssuerEncryptedBalance) &&
        mptoken[~sfIssuerKeyMirrorEpoch].value_or(0) == issuance[~sfIssuerKeyEpoch].value_or(0);
}

bool
isAuditorMirrorCurrent(SLE const& issuance, SLE const& mptoken)
{
    XRPL_ASSERT(
        issuance.getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::isAuditorMirrorCurrent : issuance MPTokenIssuance object");
    XRPL_ASSERT(
        mptoken.getType() == ltMPTOKEN, "xrpl::isAuditorMirrorCurrent : mptoken MPToken object");

    if (!issuance.isFieldPresent(sfAuditorEncryptionKey))
        return true;

    return mptoken.isFieldPresent(sfAuditorEncryptedBalance) &&
        mptoken[~sfAuditorKeyMirrorEpoch].value_or(0) == issuance[~sfAuditorKeyEpoch].value_or(0);
}

bool
areMirrorsCurrent(SLE const& issuance, SLE const& mptoken)
{
    return isIssuerMirrorCurrent(issuance, mptoken) && isAuditorMirrorCurrent(issuance, mptoken);
}

void
setIssuerMirrorCurrent(SLE const& issuance, SLE& mptoken)
{
    XRPL_ASSERT(
        issuance.getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::setIssuerMirrorCurrent : issuance MPTokenIssuance object");
    XRPL_ASSERT(
        mptoken.getType() == ltMPTOKEN, "xrpl::setIssuerMirrorCurrent : mptoken MPToken object");

    // Unlike the auditor mirror, the issuer mirror is not optional: every
    // confidential MPToken carries one, so there is no existence check here.
    //
    // Record the key and epoch under which the mirror is now encrypted. Both fields remain absent
    // at epoch 0: such mirrors use the original issuer key. The original key is stored in
    // sfInitialIssuerEncryptionKey after the first rotation.
    if (auto const epoch = issuance[~sfIssuerKeyEpoch].value_or(0); epoch != 0)
    {
        mptoken[sfIssuerKeyMirrorEpoch] = epoch;
        mptoken[sfIssuerMirrorEncryptionKey] = issuance[sfIssuerEncryptionKey];
    }
}

void
setAuditorMirrorEpoch(SLE const& issuance, SLE& mptoken)
{
    XRPL_ASSERT(
        issuance.getType() == ltMPTOKEN_ISSUANCE,
        "xrpl::setAuditorMirrorEpoch : issuance MPTokenIssuance object");
    XRPL_ASSERT(
        mptoken.getType() == ltMPTOKEN, "xrpl::setAuditorMirrorEpoch : mptoken MPToken object");

    if (!mptoken.isFieldPresent(sfAuditorEncryptedBalance))
        return;

    if (auto const epoch = issuance[~sfAuditorKeyEpoch].value_or(0); epoch != 0)
        mptoken[sfAuditorKeyMirrorEpoch] = epoch;
}

void
setMirrorsCurrent(SLE const& issuance, SLE& mptoken)
{
    setIssuerMirrorCurrent(issuance, mptoken);
    setAuditorMirrorEpoch(issuance, mptoken);
}

TER
verifySchnorrProof(Slice const& pubKeySlice, Slice const& proofSlice, UInt256 const& contextHash)
{
    if (proofSlice.size() != kEcSchnorrProofLength || pubKeySlice.size() != kEcPubKeyLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::verifySchnorrProof : callers must pre-validate proof/public key length");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (mpt_verify_convert_proof(proofSlice.data(), pubKeySlice.data(), contextHash.data()) != 0)
        return tecBAD_PROOF;

    return tesSUCCESS;
}

TER
verifyClawbackProof(
    uint64_t const amount,
    Slice const& proof,
    Slice const& pubKeySlice,
    Slice const& ciphertext,
    UInt256 const& contextHash)
{
    if (ciphertext.size() != kEcGamalEncryptedTotalLength ||
        pubKeySlice.size() != kEcPubKeyLength || proof.size() != kEcClawbackProofLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::verifyClawbackProof : callers must pre-validate ciphertext/public "
            "key/proof length");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (mpt_verify_clawback_proof(
            proof.data(), amount, pubKeySlice.data(), ciphertext.data(), contextHash.data()) != 0)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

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
    UInt256 const& contextHash)
{
    auto const recipientCount = getConfidentialRecipientCount(auditor.has_value());
    if (proof.size() != kEcSendProofLength || sender.publicKey.size() != kEcPubKeyLength ||
        sender.encryptedAmount.size() != kEcGamalEncryptedTotalLength ||
        destination.publicKey.size() != kEcPubKeyLength ||
        destination.encryptedAmount.size() != kEcGamalEncryptedTotalLength ||
        issuer.publicKey.size() != kEcPubKeyLength ||
        issuer.encryptedAmount.size() != kEcGamalEncryptedTotalLength ||
        spendingBalance.size() != kEcGamalEncryptedTotalLength ||
        amountCommitment.size() != kEcPedersenCommitmentLength ||
        balanceCommitment.size() != kEcPedersenCommitmentLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::verifySendProof : callers must pre-validate proof/participant/commitment "
            "lengths");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    std::vector<mpt_confidential_participant> participants;
    participants.reserve(recipientCount);
    participants.push_back(toParticipant(sender));
    participants.push_back(toParticipant(destination));
    participants.push_back(toParticipant(issuer));
    if (auditor)
    {
        if (auditor->publicKey.size() != kEcPubKeyLength ||
            auditor->encryptedAmount.size() != kEcGamalEncryptedTotalLength)
        {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::verifySendProof : callers must pre-validate auditor field lengths");
            return tecINTERNAL;
            // LCOV_EXCL_STOP
        }
        participants.push_back(toParticipant(*auditor));
    }
    if (participants.size() != recipientCount)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::verifySendProof : participant count must match the requested recipient "
            "count");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (mpt_verify_send_proof(
            proof.data(),
            participants.data(),
            recipientCount,
            spendingBalance.data(),
            amountCommitment.data(),
            balanceCommitment.data(),
            contextHash.data()) != 0)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

TER
verifyConvertBackProof(
    Slice const& proof,
    Slice const& pubKeySlice,
    Slice const& spendingBalance,
    Slice const& balanceCommitment,
    uint64_t amount,
    UInt256 const& contextHash)
{
    if (proof.size() != kEcConvertBackProofLength || pubKeySlice.size() != kEcPubKeyLength ||
        spendingBalance.size() != kEcGamalEncryptedTotalLength ||
        balanceCommitment.size() != kEcPedersenCommitmentLength)
    {
        // LCOV_EXCL_START
        UNREACHABLE(
            "xrpl::verifyConvertBackProof : callers must pre-validate proof/public "
            "key/balance/commitment lengths");
        return tecINTERNAL;
        // LCOV_EXCL_STOP
    }

    if (mpt_verify_convert_back_proof(
            proof.data(),
            pubKeySlice.data(),
            spendingBalance.data(),
            balanceCommitment.data(),
            amount,
            contextHash.data()) != 0)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

UInt256
getBallotCastContextHash(AccountID const& account, UInt256 const& ballotID, std::uint32_t sequence)
{
    // Domain-separated from other confidential context hashes by a distinct tag.
    return sha512Half(std::uint16_t(0x4243) /* 'BC' */, account, ballotID, sequence);
}

UInt256
getBallotFinalizeContextHash(
    AccountID const& account,
    UInt256 const& ballotID,
    std::uint32_t sequence)
{
    return sha512Half(std::uint16_t(0x4246) /* 'BF' */, account, ballotID, sequence);
}

TER
verifyBallotRangeProof(
    Slice const& proof,
    std::vector<Slice> const& commitments,
    UInt256 const& contextHash)
{
    std::vector<std::uint8_t const*> ptrs;
    ptrs.reserve(commitments.size());
    for (auto const& c : commitments)
    {
        if (c.size() != kEcPedersenCommitmentLength)
            return tecINTERNAL;  // LCOV_EXCL_LINE
        ptrs.push_back(c.data());
    }

    if (mpt_verify_aggregated_bulletproof(
            proof.data(), proof.size(), ptrs.data(), ptrs.size(), contextHash.data()) != 0)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

TER
verifyBallotVoteLinkage(
    std::vector<Slice> const& pubKeys,
    Slice const& c1,
    std::vector<Slice> const& c2PerKey,
    Slice const& commitment,
    Slice const& proof,
    UInt256 const& contextHash)
{
    auto const n = pubKeys.size();
    if (n == 0 || n > 3 || c2PerKey.size() != n)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    if (proof.size() != kEcSendSigmaProofLength)
        return tecBAD_PROOF;
    if (c1.size() != kEcCiphertextComponentLength ||
        commitment.size() != kEcPedersenCommitmentLength)
        return tecBAD_PROOF;

    auto* const ctx = secp256k1Context();

    secp256k1_pubkey c1Pt;
    if (secp256k1_ec_pubkey_parse(ctx, &c1Pt, c1.data(), c1.size()) != 1)
        return tecBAD_PROOF;

    std::vector<secp256k1_pubkey> c2Pts(n);
    std::vector<secp256k1_pubkey> pkPts(n);
    for (std::size_t i = 0; i < n; ++i)
    {
        if (c2PerKey[i].size() != kEcCiphertextComponentLength ||
            pubKeys[i].size() != kEcPubKeyLength)
            return tecBAD_PROOF;
        if (secp256k1_ec_pubkey_parse(ctx, &c2Pts[i], c2PerKey[i].data(), c2PerKey[i].size()) != 1)
            return tecBAD_PROOF;
        if (secp256k1_ec_pubkey_parse(ctx, &pkPts[i], pubKeys[i].data(), pubKeys[i].size()) != 1)
            return tecBAD_PROOF;
    }

    secp256k1_pubkey pcm;
    if (secp256k1_ec_pubkey_parse(ctx, &pcm, commitment.data(), commitment.size()) != 1)
        return tecBAD_PROOF;

    // Canonical vacuous balance witness: sk_A = 1 makes pk_A = B1 = B2 = G, and
    // rho_b = 1 with b = 0 makes PC_b = H. Both sides derive these identically,
    // so nothing balance-related is carried on the wire and the terms constrain
    // nothing about the vote.
    std::array<std::uint8_t, kEcScalarLength> one{};
    one[kEcScalarLength - 1] = 1;
    secp256k1_pubkey pkA;
    if (secp256k1_ec_pubkey_create(ctx, &pkA, one.data()) != 1)
        return tecINTERNAL;  // LCOV_EXCL_LINE
    secp256k1_pubkey pcb;
    if (secp256k1_mpt_get_h_generator(ctx, &pcb) != 1)
        return tecINTERNAL;  // LCOV_EXCL_LINE

    if (secp256k1_compact_standard_verify(
            ctx,
            proof.data(),
            n,
            &c1Pt,
            c2Pts.data(),
            pkPts.data(),
            &pcm,
            &pkA,
            &pcb,
            &pkA,  // B1 = G
            &pkA,  // B2 = G
            contextHash.data()) != 1)
    {
        return tecBAD_PROOF;
    }

    return tesSUCCESS;
}

}  // namespace xrpl
