#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/falcon.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

// The PQClean header declares C functions without extern "C".
extern "C" {
#include <pqclean_falcon-padded-512_clean/api.h>
}

namespace xrpl::detail {

namespace {

// The sizes of the Falcon row of key_algorithms.macro are the library's.
constexpr KeyAlgorithm kRow =
    *std::ranges::find(kKeyAlgorithms, KeyType::Falcon, &KeyAlgorithm::type);
static_assert(kRow.publicKeySize == PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_PUBLICKEYBYTES);
static_assert(kRow.publicKeySize == PublicKey::kFalconSize);
static_assert(kRow.minSignatureSize == PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_BYTES);
static_assert(kRow.maxSignatureSize == PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_BYTES);
static_assert(kRow.maxSignatureSize == PublicKey::kFalconSignatureSize);

// Signs `m` with a Falcon secret key: the padded form, PublicKey::kFalconSignatureSize bytes.
Buffer
signFalcon(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kFalconSize)
        Throw<std::invalid_argument>("sign: a Falcon key needs a 1281-byte secret key");

    Buffer sig(PublicKey::kFalconSignatureSize);
    std::size_t len = 0;
    if (PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_signature(
            sig.data(), &len, m.data(), m.size(), sk.data()) != 0)
        Throw<std::invalid_argument>("sign: the Falcon secret key does not decode");
    if (len != PublicKey::kFalconSignatureSize)
        logicError("sign: a padded Falcon signature is not 666 bytes");
    return sig;
}

// Verifies a Falcon signature on `m`. Only the padded form, exactly kFalconSignatureSize bytes, is
// accepted: liboqs also accepts the compressed form of the same signature, and a second encoding
// would let anyone change a transaction's ID.
bool
verifyFalcon(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    if (sig.size() != PublicKey::kFalconSignatureSize)
        return false;
    return PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_verify(
               sig.data(), sig.size(), m.data(), m.size(), publicKey.data()) == 0;
}

// A digest is signed as a 32-byte message.
Buffer
falconSignDigest(SecretKey const& sk, UInt256 const& digest)
{
    return signFalcon(sk, Slice{digest.data(), digest.size()});
}

bool
falconVerifyDigest(
    PublicKey const& publicKey,
    UInt256 const& digest,
    Slice const& sig,
    bool) noexcept
{
    return verifyFalcon(publicKey, Slice{digest.data(), digest.size()}, sig);
}

Buffer
falconSignMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    return signFalcon(sk, m);
}

bool
falconVerifyMessage(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    return verifyFalcon(publicKey, m, sig);
}

PublicKey
falconDerivePublic(SecretKey const& sk)
{
    if (sk.size() != SecretKey::kFalconSize)
        Throw<std::invalid_argument>("derivePublicKey: a Falcon key needs a 1281-byte secret key");

    std::uint8_t pk[PublicKey::kFalconSize];
    if (xrpl_falcon_public_from_secret(pk, sk.data()) != 0)
        Throw<std::invalid_argument>("derivePublicKey: not a Falcon-512 secret key");
    return PublicKey{Slice{pk, sizeof(pk)}};
}

std::pair<PublicKey, SecretKey>
falconKeyPairFromSeed(Seed const& seed)
{
    auto const sk = generateSecretKey(KeyType::Falcon, seed);
    return {falconDerivePublic(sk), sk};
}

}  // namespace

constinit KeyOperations const kFalconOperations{
    .signDigest = &falconSignDigest,
    .verifyDigest = &falconVerifyDigest,
    .signMessage = &falconSignMessage,
    .verifyMessage = &falconVerifyMessage,
    .derivePublic = &falconDerivePublic,
    .keyPairFromSeed = &falconKeyPairFromSeed,
};

}  // namespace xrpl::detail
