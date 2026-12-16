#include <xrpl/protocol/detail/DilithiumAlgorithm.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/rngfill.h>
#include <xrpl/crypto/csprng.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>

#pragma push_macro("L")
#pragma push_macro("K")
#pragma push_macro("N")
#pragma push_macro("S")
#pragma push_macro("U")
#pragma push_macro("D")
#undef L
#undef K
#undef N
#undef S
#undef U
#undef D

extern "C" {
#include <fips202.h>
#include <packing.h>
#include <params.h>
#include <polyvec.h>
#include <sign.h>
}

// Define the dilithium functions and sizes with respect to functions named here
#ifndef CRYPTO_PUBLICKEYBYTES
#define CRYPTO_PUBLICKEYBYTES pqcrystals_dilithium2_PUBLICKEYBYTES
#endif

#ifndef CRYPTO_SECRETKEYBYTES
#define CRYPTO_SECRETKEYBYTES pqcrystals_dilithium2_SECRETKEYBYTES
#endif

#ifndef CRYPTO_BYTES
#define CRYPTO_BYTES pqcrystals_dilithium2_BYTES
#endif

// Ties params.h's resolved size to the mode the archive was actually compiled
// with (cmake/deps/dilithium.cmake), so a future mode change that isn't
// propagated to this translation unit fails the build instead of overflowing
// the buffers that SecretKey.cpp sizes from these constants.
static_assert(
    CRYPTO_PUBLICKEYBYTES == xrpl::detail::kDilithiumPublicKeySize,
    "Dilithium public key size mismatch");
static_assert(
    CRYPTO_SECRETKEYBYTES == xrpl::detail::kDilithiumSecretKeySize,
    "Dilithium secret key size mismatch");
static_assert(
    CRYPTO_BYTES == xrpl::detail::kDilithiumSignatureSize,
    "Dilithium signature size mismatch");

#ifndef crypto_sign_keypair
#define crypto_sign_keypair pqcrystals_dilithium2_ref_keypair
#endif

#ifndef crypto_sign_signature
#define crypto_sign_signature pqcrystals_dilithium2_ref_signature
#endif

extern "C" void
randombytes(uint8_t* buf, size_t size)
{
    beast::rngfill(buf, size, xrpl::cryptoPrng());
}

namespace xrpl::detail {

// FIPS 204 ML-DSA.KeyGen_internal(xi): the steps of the library's crypto_sign_keypair with xi
// supplied instead of drawn from randombytes.
void
dilithiumKeypairFromSeed(uint8_t* pk, uint8_t* sk, uint8_t const* xi)
{
    uint8_t seedbuf[(2 * SEEDBYTES) + CRHBYTES];
    uint8_t tr[TRBYTES];
    polyvecl mat[K], s1, s1hat;
    polyveck t1, t0, s2;

    std::memcpy(seedbuf, xi, SEEDBYTES);
    seedbuf[SEEDBYTES + 0] = K;
    seedbuf[SEEDBYTES + 1] = L;
    shake256(seedbuf, (2 * SEEDBYTES) + CRHBYTES, seedbuf, SEEDBYTES + 2);
    uint8_t const* rho = seedbuf;
    uint8_t const* rhoprime = rho + SEEDBYTES;
    uint8_t const* key = rhoprime + CRHBYTES;

    polyvec_matrix_expand(mat, rho);
    polyvecl_uniform_eta(&s1, rhoprime, 0);
    polyveck_uniform_eta(&s2, rhoprime, L);

    s1hat = s1;
    polyvecl_ntt(&s1hat);
    polyvec_matrix_pointwise_montgomery(&t1, mat, &s1hat);
    polyveck_reduce(&t1);
    polyveck_invntt_tomont(&t1);
    polyveck_add(&t1, &t1, &s2);

    polyveck_caddq(&t1);
    polyveck_power2round(&t1, &t0, &t1);
    pack_pk(pk, rho, &t1);

    shake256(tr, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
    pack_sk(sk, rho, tr, key, &t0, &s1, &s2);

    secureErase(seedbuf, sizeof(seedbuf));
    secureErase(&s1, sizeof(s1));
    secureErase(&s1hat, sizeof(s1hat));
    secureErase(&s2, sizeof(s2));
    secureErase(&t0, sizeof(t0));
    secureErase(&t1, sizeof(t1));
}

namespace {

// Recomputes the public key of a packed ML-DSA-44 secret key, t1 = Power2Round(A s1 + s2), and
// returns whether the secret's tr is H(pk, 64), as FIPS 204 Algorithm 6 line 9 makes it.
bool
dilithiumPublicKeyFromSecret(uint8_t* pk, uint8_t const* sk)
{
    uint8_t seedbuf[(2 * SEEDBYTES) + TRBYTES];
    uint8_t* rho = seedbuf;
    uint8_t* tr = rho + SEEDBYTES;
    uint8_t* key = tr + TRBYTES;
    polyvecl mat[K], s1, s1hat;
    polyveck t0, t1, s2;

    unpack_sk(rho, tr, key, &t0, &s1, &s2, sk);

    polyvec_matrix_expand(mat, rho);
    s1hat = s1;
    polyvecl_ntt(&s1hat);
    polyvec_matrix_pointwise_montgomery(&t1, mat, &s1hat);
    polyveck_reduce(&t1);
    polyveck_invntt_tomont(&t1);
    polyveck_add(&t1, &t1, &s2);

    polyveck_caddq(&t1);
    polyveck_power2round(&t1, &t0, &t1);
    pack_pk(pk, rho, &t1);

    uint8_t trOfPk[TRBYTES];
    shake256(trOfPk, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
    bool const trMatches = std::equal(trOfPk, trOfPk + TRBYTES, tr);

    secureErase(seedbuf, sizeof(seedbuf));
    secureErase(&s1, sizeof(s1));
    secureErase(&s1hat, sizeof(s1hat));
    secureErase(&s2, sizeof(s2));
    secureErase(&t0, sizeof(t0));
    return trMatches;
}

}  // namespace

void
dilithiumRandomKeypair(uint8_t* pk, uint8_t* sk)
{
    crypto_sign_keypair(pk, sk);
}

namespace {

// The sizes of the Dilithium row of key_algorithms.macro are the library's.
constexpr KeyAlgorithm kRow =
    *std::ranges::find(kKeyAlgorithms, KeyType::Dilithium, &KeyAlgorithm::type);
static_assert(kRow.publicKeySize == CRYPTO_PUBLICKEYBYTES);
static_assert(kRow.minSignatureSize == CRYPTO_BYTES);
static_assert(kRow.maxSignatureSize == CRYPTO_BYTES);
static_assert(kRow.secretKeySize == CRYPTO_SECRETKEYBYTES);

Buffer
signDigest(SecretKey const& sk, UInt256 const& digest)
{
    if (sk.size() != kDilithiumSecretKeySize)
    {
        Throw<std::invalid_argument>("signDigest: a Dilithium key needs a 2560-byte secret key");
    }

    uint8_t sig[CRYPTO_BYTES];
    size_t len = 0;
    // Sign the digest data directly, with an empty context string
    if (crypto_sign_signature(
            sig,
            &len,
            reinterpret_cast<unsigned char const*>(digest.data()),
            digest.size(),
            nullptr,
            0,
            sk.data()) != 0)
        logicError("signDigest: crypto_sign_signature failed");
    return Buffer{sig, len};
}

bool
verifyDigest(PublicKey const& publicKey, UInt256 const& digest, Slice const& sig, bool) noexcept
{
    // api.h declares every mode; this unit is bound to mode 2 (ML-DSA-44) by
    // the pqcrystals_dilithium2_* names. An archive built for another
    // DILITHIUM_MODE exports no pqcrystals_dilithium2_ref_verify, so the link
    // fails.
    // Verify the digest data directly, with an empty context string
    return pqcrystals_dilithium2_ref_verify(
               sig.data(),
               sig.size(),
               reinterpret_cast<unsigned char const*>(digest.data()),
               digest.size(),
               nullptr,
               0,
               publicKey.data()) == 0;
}

Buffer
signMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    if (sk.size() != kDilithiumSecretKeySize)
        Throw<std::invalid_argument>("sign: a Dilithium key needs a 2560-byte secret key");

    uint8_t sig[CRYPTO_BYTES];
    size_t len = 0;
    if (crypto_sign_signature(sig, &len, m.data(), m.size(), nullptr, 0, sk.data()) != 0)
        logicError("sign: crypto_sign_signature failed");
    return Buffer{sig, len};
}

bool
verifyMessage(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    return pqcrystals_dilithium2_ref_verify(
               sig.data(), sig.size(), m.data(), m.size(), nullptr, 0, publicKey.data()) == 0;
}

PublicKey
derivePublic(SecretKey const& sk)
{
    if (sk.size() != kDilithiumSecretKeySize)
    {
        Throw<std::invalid_argument>(
            "derivePublicKey: a Dilithium key needs a 2560-byte secret key");
    }

    uint8_t pkData[CRYPTO_PUBLICKEYBYTES];
    if (!detail::dilithiumPublicKeyFromSecret(pkData, sk.data()))
    {
        Throw<std::invalid_argument>(
            "derivePublicKey: Dilithium secret key does not match its public key");
    }

    return PublicKey{Slice{pkData, CRYPTO_PUBLICKEYBYTES}};
}

std::pair<PublicKey, SecretKey>
keyPairFromSeed(Seed const& seed)
{
    auto const sk = generateSecretKey(KeyType::Dilithium, seed);
    return {derivePublic(sk), sk};
}

}  // namespace

constinit KeyOperations const kDilithiumOperations{
    .signDigest = &signDigest,
    .verifyDigest = &verifyDigest,
    .signMessage = &signMessage,
    .verifyMessage = &verifyMessage,
    .derivePublic = &derivePublic,
    .keyPairFromSeed = &keyPairFromSeed,
};

}  // namespace xrpl::detail

#pragma pop_macro("K")
#pragma pop_macro("L")
#pragma pop_macro("N")
#pragma pop_macro("S")
#pragma pop_macro("U")
#pragma pop_macro("D")
