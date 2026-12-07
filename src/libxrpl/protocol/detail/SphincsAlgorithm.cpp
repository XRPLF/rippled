// SLH-DSA-SHA2-128s (FIPS 205, Section 11, Table 2): the pure variant with an empty context, as
// slhdsa-c's slh_sign and slh_verify make and check it. It is not round-3 SPHINCS+, whose
// signatures differ. The row is named "sphincs" after the family, as "falcon" names Falcon-512.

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

#include <slh_dsa_c/slh_dsa.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace xrpl::detail {

namespace {

constexpr KeyAlgorithm kRow =
    *std::ranges::find(kKeyAlgorithms, KeyType::Sphincs, &KeyAlgorithm::type);

// The security parameter n of SLH-DSA-SHA2-128s: the size of PK.seed, PK.root, SK.seed, SK.prf
// and of the randomness of a hedged signature.
constexpr std::size_t kN = 16;
// The size of a signature (FIPS 205, Table 2).
constexpr std::size_t kSignatureSize = 7856;

static_assert(kRow.publicKeySize == 1 + (2 * kN));
static_assert(kRow.headers.size() == 1);
static_assert(kRow.minSignatureSize == kSignatureSize);
static_assert(kRow.maxSignatureSize == kSignatureSize);
static_assert(SecretKey::kSphincsSize == 4 * kN);

// Signs `m` with a SLH-DSA secret key: hedged, with kN random bytes from cryptoPrng().
Buffer
signSphincs(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kSphincsSize)
        Throw<std::invalid_argument>("sign: a SLH-DSA key needs a 64-byte secret key");

    std::array<std::uint8_t, kN> addrnd{};
    beast::rngfill(addrnd.data(), addrnd.size(), cryptoPrng());

    Buffer sig(kSignatureSize);
    auto const size = slh_sign(
        sig.data(), m.data(), m.size(), nullptr, 0, sk.data(), addrnd.data(), &slh_dsa_sha2_128s);
    if (size != kSignatureSize)
        logicError("sign: a SLH-DSA-SHA2-128s signature is not 7856 bytes");
    return sig;
}

// Verifies a SLH-DSA signature on `m`. The signature's size is checked here, before slhdsa-c runs:
// its slh_verify reads the kN bytes of R from the signature before it checks the signature's size.
// The key needs no check: verify and verifyDigest reach this row only for a key that
// keyAlgorithmOf matched to it.
bool
verifySphincs(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    if (sig.size() != kSignatureSize)
        return false;
    return slh_verify(
               m.data(),
               m.size(),
               sig.data(),
               sig.size(),
               nullptr,
               0,
               publicKey.data() + 1,
               &slh_dsa_sha2_128s) == 1;
}

// A digest is signed as a 32-byte message.
Buffer
signDigest(SecretKey const& sk, UInt256 const& digest)
{
    return signSphincs(sk, Slice{digest.data(), digest.size()});
}

bool
verifyDigest(PublicKey const& publicKey, UInt256 const& digest, Slice const& sig, bool) noexcept
{
    return verifySphincs(publicKey, Slice{digest.data(), digest.size()}, sig);
}

Buffer
signMessage(PublicKey const&, SecretKey const& sk, Slice const& m)
{
    return signSphincs(sk, m);
}

bool
verifyMessage(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    return verifySphincs(publicKey, m, sig);
}

// The public key of a secret key SK.seed || SK.prf || PK.seed || PK.root. PK.root is computed
// again from SK.seed and PK.seed, and a secret key whose stored PK.root differs is refused: the
// check of a private key by regeneration that FIPS 205 describes.
PublicKey
derivePublic(SecretKey const& sk)
{
    if (sk.size() != SecretKey::kSphincsSize)
        Throw<std::invalid_argument>("derivePublicKey: a SLH-DSA key needs a 64-byte secret key");

    std::array<std::uint8_t, SecretKey::kSphincsSize> regenerated{};
    std::array<std::uint8_t, 2 * kN> pk{};
    if (slh_keygen_internal(
            regenerated.data(),
            pk.data(),
            sk.data(),
            sk.data() + kN,
            sk.data() + (2 * kN),
            &slh_dsa_sha2_128s) != 0)
    {
        secureErase(regenerated.data(), regenerated.size());
        logicError("derivePublicKey: SLH-DSA key generation failed");
    }
    secureErase(regenerated.data(), regenerated.size());

    if (std::memcmp(pk.data() + kN, sk.data() + (3 * kN), kN) != 0)
        Throw<std::invalid_argument>("derivePublicKey: not a SLH-DSA-SHA2-128s secret key");

    std::array<std::uint8_t, 1 + (2 * kN)> bytes{};
    bytes[0] = kRow.headers[0];
    std::ranges::copy(pk, bytes.begin() + 1);
    return PublicKey{Slice{bytes.data(), bytes.size()}};
}

}  // namespace

constinit KeyOperations const kSphincsOperations{
    .signDigest = &signDigest,
    .verifyDigest = &verifyDigest,
    .signMessage = &signMessage,
    .verifyMessage = &verifyMessage,
    .derivePublic = &derivePublic,
};

}  // namespace xrpl::detail
