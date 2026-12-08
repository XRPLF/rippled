#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/shrincs.h>
#include <xrpl/protocol/digest.h>

#include <rs_shrincs_cxxbridge/lib.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace xrpl::detail {

namespace {

// Where the two structure bytes of the stateful tree are in a secret key.
constexpr std::size_t kStructureOffset = 64;

static_assert(PublicKey::kShrincsSize == 1 + kShrincsSeedSize);
static_assert(SecretKey::kShrincsSize == kStructureOffset + 2 + 16);

}  // namespace

SecretKey
shrincsSecretKey(Slice const& shrincsSeed, ShrincsStructure const& structure)
{
    std::array<std::uint8_t, SecretKey::kShrincsSize> sk{};
    if (!rs::shrincs::keygen(
            {shrincsSeed.data(), shrincsSeed.size()},
            {structure.data(), structure.size()},
            {sk.data(), sk.size()}))
    {
        logicError("shrincsSecretKey: SHRINCS key generation failed");
    }
    SecretKey const result{Slice{sk.data(), sk.size()}};
    secureErase(sk.data(), sk.size());
    return result;
}

SecretKey
shrincsSecretKey(std::string_view roleTag, Seed const& seed, ShrincsStructure const& structure)
{
    Sha512Hasher h;
    h(roleTag.data(), roleTag.size());
    h(seed.data(), seed.size());
    auto digest = static_cast<Sha512Hasher::result_type>(h);
    auto sk = shrincsSecretKey(Slice{digest.data(), kShrincsSeedSize}, structure);
    secureErase(digest.data(), digest.size());
    return sk;
}

Buffer
shrincsSign(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kShrincsSize)
        Throw<std::invalid_argument>("sign: a SHRINCS key needs an 82-byte secret key");

    Buffer sig(PublicKey::kShrincsStatelessSignatureSize);
    if (!rs::shrincs::sign_stateless(
            {m.data(), m.size()}, {sk.data(), sk.size()}, {sig.data(), sig.size()}))
    {
        Throw<std::invalid_argument>("sign: the SHRINCS secret key has an invalid tree");
    }
    return sig;
}

bool
shrincsVerify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    bool const stateful = sig.size() >= PublicKey::kShrincsMinSignatureSize &&
        sig.size() <= PublicKey::kShrincsMaxStatefulSignatureSize;
    if (!stateful && sig.size() != PublicKey::kShrincsStatelessSignatureSize)
        return false;
    return rs::shrincs::verify(
        {m.data(), m.size()}, {sig.data(), sig.size()}, {publicKey.data() + 1, kShrincsSeedSize});
}

PublicKey
shrincsPublicKey(SecretKey const& sk)
{
    if (sk.size() != SecretKey::kShrincsSize)
        Throw<std::invalid_argument>("derivePublicKey: a SHRINCS key needs an 82-byte secret key");

    std::array<std::uint8_t, SecretKey::kShrincsSize> regenerated{};
    bool const generated = rs::shrincs::keygen(
        {sk.data(), kShrincsSeedSize},
        {sk.data() + kStructureOffset, 2},
        {regenerated.data(), regenerated.size()});
    bool const same =
        generated && std::memcmp(regenerated.data(), sk.data(), regenerated.size()) == 0;
    secureErase(regenerated.data(), regenerated.size());
    if (!same)
        Throw<std::invalid_argument>("derivePublicKey: not a SHRINCS secret key");

    // The public key is pk_seed, sl_root and sf_root.
    std::array<std::uint8_t, PublicKey::kShrincsSize> bytes{};
    bytes[0] = kShrincsPublicKeyHeader;
    std::memcpy(bytes.data() + 1, sk.data() + 32, 32);
    std::memcpy(bytes.data() + 33, sk.data() + kStructureOffset + 2, 16);
    return PublicKey{Slice{bytes.data(), bytes.size()}};
}

}  // namespace xrpl::detail
