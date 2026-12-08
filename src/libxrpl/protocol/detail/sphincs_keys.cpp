#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/utility/rngfill.h>
#include <xrpl/crypto/csprng.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/detail/sphincs.h>

#include <slh_dsa_c/slh_dsa.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace xrpl::detail {

namespace {

// The security parameter n of SLH-DSA-SHA2-128s: the size of PK.seed, PK.root, SK.seed, SK.prf
// and of the randomness of a hedged signature.
constexpr std::size_t kN = 16;

static_assert(PublicKey::kSphincsSize == 1 + (2 * kN));
static_assert(SecretKey::kSphincsSize == 4 * kN);
static_assert(kSphincsSeedSize == 3 * kN);

}  // namespace

SecretKey
sphincsSecretKey(std::array<std::uint8_t, kSphincsSeedSize> const& seed)
{
    std::array<std::uint8_t, SecretKey::kSphincsSize> sk{};
    std::array<std::uint8_t, 2 * kN> pk{};
    if (slh_keygen_internal(
            sk.data(),
            pk.data(),
            seed.data(),
            seed.data() + kN,
            seed.data() + (2 * kN),
            &slh_dsa_sha2_128s) != 0)
    {
        secureErase(sk.data(), sk.size());
        logicError("sphincsSecretKey: SLH-DSA key generation failed");
    }
    SecretKey const result{Slice{sk.data(), sk.size()}};
    secureErase(sk.data(), sk.size());
    return result;
}

Buffer
sphincsSign(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kSphincsSize)
        Throw<std::invalid_argument>("sign: a SLH-DSA key needs a 64-byte secret key");

    std::array<std::uint8_t, kN> addrnd{};
    beast::rngfill(addrnd.data(), addrnd.size(), cryptoPrng());

    Buffer sig(PublicKey::kSphincsSignatureSize);
    auto const size = slh_sign(
        sig.data(), m.data(), m.size(), nullptr, 0, sk.data(), addrnd.data(), &slh_dsa_sha2_128s);
    if (size != PublicKey::kSphincsSignatureSize)
        logicError("sign: a SLH-DSA-SHA2-128s signature is not 7856 bytes");
    return sig;
}

bool
sphincsVerify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    // slhdsa-c's slh_verify reads the kN bytes of R from the signature before it checks the
    // signature's size, so the size is checked first.
    if (sig.size() != PublicKey::kSphincsSignatureSize)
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

PublicKey
sphincsPublicKey(SecretKey const& sk)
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

    std::array<std::uint8_t, PublicKey::kSphincsSize> bytes{};
    bytes[0] = kSphincsPublicKeyHeader;
    std::ranges::copy(pk, bytes.begin() + 1);
    return PublicKey{Slice{bytes.data(), bytes.size()}};
}

}  // namespace xrpl::detail
