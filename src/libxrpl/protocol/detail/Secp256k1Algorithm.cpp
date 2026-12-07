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

#include <secp256k1.h>

#include <cstddef>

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
};

}  // namespace xrpl::detail
