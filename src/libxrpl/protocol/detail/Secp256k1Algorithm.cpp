#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/detail/secp256k1.h>
#include <xrpl/protocol/digest.h>

#include <boost/assert.hpp>
#include <boost/multiprecision/number.hpp>

#include <secp256k1.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace xrpl {

// Parse a length-prefixed number
//  Format: 0x02 <length-byte> <number>
static std::optional<Slice>
sigPart(Slice& buf)
{
    if (buf.size() < 3 || buf[0] != 0x02)
        return std::nullopt;
    auto const len = buf[1];
    buf += 2;
    if (len > buf.size() || len < 1 || len > 33)
        return std::nullopt;
    // Can't be negative
    if ((buf[0] & 0x80) != 0)
        return std::nullopt;
    if (buf[0] == 0)
    {
        // Can't be zero
        if (len == 1)
            return std::nullopt;
        // Can't be padded
        if ((buf[1] & 0x80) == 0)
            return std::nullopt;
    }
    std::optional<Slice> number = Slice(buf.data(), len);
    buf += len;
    return number;
}

static std::string
sliceToHex(Slice const& slice)
{
    std::string s;
    if ((slice[0] & 0x80) != 0)
    {
        s.reserve(2 * (slice.size() + 2));
        s = "0x00";
    }
    else
    {
        s.reserve(2 * (slice.size() + 1));
        s = "0x";
    }
    for (std::uint8_t const byte : slice)
    {
        static constexpr char kHex[] = "0123456789ABCDEF";
        s += kHex[((byte & 0xf0) >> 4)];
        s += kHex[((byte & 0x0f) >> 0)];
    }
    return s;
}

/**
 * Determine whether a signature is canonical.
 * Canonical signatures are important to protect against signature morphing
 * attacks.
 * @param vSig the signature data
 * @param sigLen the length of the signature
 * @param strict_param whether to enforce strictly canonical semantics
 *
 * @note For more details please see:
 * https://xrpl.org/transaction-malleability.html
 * https://bitcointalk.org/index.php?topic=8392.msg127623#msg127623
 * https://github.com/sipa/bitcoin/commit/58bc86e37fda1aec270bccb3df6c20fbd2a6591c
 */
std::optional<ECDSACanonicality>
ecdsaCanonicality(Slice const& sig)
{
    using UInt264 = boost::multiprecision::number<boost::multiprecision::cpp_int_backend<
        264,
        264,
        boost::multiprecision::signed_magnitude,
        boost::multiprecision::unchecked,
        void>>;

    static UInt264 const kG(
        "0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141");  // NOLINT(readability-identifier-naming)

    // The format of a signature should be:
    // <30> <len> [ <02> <lenR> <R> ] [ <02> <lenS> <S> ]
    if ((sig.size() < 8) || (sig.size() > 72))
        return std::nullopt;
    if ((sig[0] != 0x30) || (sig[1] != (sig.size() - 2)))
        return std::nullopt;
    Slice p = sig + 2;
    auto r = sigPart(p);
    auto s = sigPart(p);
    if (!r || !s || !p.empty())
        return std::nullopt;

    UInt264 const rNum(sliceToHex(*r));
    if (rNum >= kG)
        return std::nullopt;

    UInt264 const sNum(sliceToHex(*s));
    if (sNum >= kG)
        return std::nullopt;

    // (R,S) and (R,G-S) are canonical,
    // but is fully canonical when S <= G-S
    auto const Sp = kG - sNum;  // NOLINT(readability-identifier-naming)
    if (sNum > Sp)
        return ECDSACanonicality::Canonical;
    return ECDSACanonicality::FullyCanonical;
}

}  // namespace xrpl

namespace xrpl::detail {

namespace {

Buffer
secp256k1SignDigest(SecretKey const& sk, UInt256 const& digest)
{
    BOOST_ASSERT(sk.size() == 32);
    secp256k1_ecdsa_signature sigImp;
    if (secp256k1_ecdsa_sign(
            secp256k1Context(),
            &sigImp,
            reinterpret_cast<unsigned char const*>(digest.data()),
            reinterpret_cast<unsigned char const*>(sk.data()),
            secp256k1_nonce_function_rfc6979,
            nullptr) != 1)
        logicError("sign: secp256k1_ecdsa_sign failed");

    unsigned char sig[72];
    size_t len = sizeof(sig);
    if (secp256k1_ecdsa_signature_serialize_der(secp256k1Context(), sig, &len, &sigImp) != 1)
        logicError("sign: secp256k1_ecdsa_signature_serialize_der failed");

    return Buffer{sig, len};
}

bool
secp256k1VerifyDigest(
    PublicKey const& publicKey,
    UInt256 const& digest,
    Slice const& sig,
    bool mustBeFullyCanonical) noexcept
{
    auto const canonicality = ecdsaCanonicality(sig);
    if (!canonicality)
        return false;
    if (mustBeFullyCanonical && (*canonicality != ECDSACanonicality::FullyCanonical))
        return false;

    secp256k1_pubkey pubkeyImp;
    if (secp256k1_ec_pubkey_parse(
            secp256k1Context(),
            &pubkeyImp,
            reinterpret_cast<unsigned char const*>(publicKey.data()),
            publicKey.size()) != 1)
        return false;

    secp256k1_ecdsa_signature sigImp;
    if (secp256k1_ecdsa_signature_parse_der(
            secp256k1Context(),
            &sigImp,
            reinterpret_cast<unsigned char const*>(sig.data()),
            sig.size()) != 1)
        return false;
    if (*canonicality != ECDSACanonicality::FullyCanonical)
    {
        secp256k1_ecdsa_signature sigNorm;
        if (secp256k1_ecdsa_signature_normalize(secp256k1Context(), &sigNorm, &sigImp) != 1)
            return false;
        return secp256k1_ecdsa_verify(
                   secp256k1Context(),
                   &sigNorm,
                   reinterpret_cast<unsigned char const*>(digest.data()),
                   &pubkeyImp) == 1;
    }
    return secp256k1_ecdsa_verify(
               secp256k1Context(),
               &sigImp,
               reinterpret_cast<unsigned char const*>(digest.data()),
               &pubkeyImp) == 1;
}

// The message is first hashed with SHA512-Half, and the digest is signed.
Buffer
secp256k1SignMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    Sha512HalfHasher h;
    h(m.data(), m.size());
    return secp256k1SignDigest(sk, Sha512HalfHasher::result_type(h));
}

bool
secp256k1VerifyMessage(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    return secp256k1VerifyDigest(publicKey, sha512Half(m), sig, true);
}

PublicKey
secp256k1DerivePublic(SecretKey const& sk)
{
    secp256k1_pubkey pubkeyImp;
    if (secp256k1_ec_pubkey_create(
            secp256k1Context(), &pubkeyImp, reinterpret_cast<unsigned char const*>(sk.data())) != 1)
        logicError("derivePublicKey: secp256k1_ec_pubkey_create failed");

    unsigned char pubkey[33];
    std::size_t len = sizeof(pubkey);
    if (secp256k1_ec_pubkey_serialize(
            secp256k1Context(), pubkey, &len, &pubkeyImp, SECP256K1_EC_COMPRESSED) != 1)
        logicError("derivePublicKey: secp256k1_ec_pubkey_serialize failed");

    return PublicKey{Slice{pubkey, len}};
}

}  // namespace

constinit KeyOperations const kSecp256k1Operations{
    .signDigest = &secp256k1SignDigest,
    .verifyDigest = &secp256k1VerifyDigest,
    .signMessage = &secp256k1SignMessage,
    .verifyMessage = &secp256k1VerifyMessage,
    .derivePublic = &secp256k1DerivePublic,
    .keyPairFromSeed = &secp256k1KeyPairFromSeed,
};

}  // namespace xrpl::detail
