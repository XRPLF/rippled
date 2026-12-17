#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <ed25519.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace xrpl::detail {

namespace {

/**
 * Check whether an Ed25519 signature is in canonical form.
 *
 * An Ed25519 signature is 64 bytes and is composed of two parts:
 * - a 32-byte encoded curve point (R); followed by
 * - a 32-byte little-endian scalar (S).
 *
 * The scalar is only meaningful modulo the order of the curve's
 * prime-order subgroup (L). For any valid scalar S, S + L would
 * verify as well. This would make signatures malleable.
 *
 * To prevent this, RFC 8032 5.1.7 requires a verifier to reject
 * any signatures where the scalar is not strictly less than the
 * subgroup order (S < L). The ed25519-donna library does not do
 * this check internally, so we do it ourselves, before we check
 * the signature for validity.
 *
 * @param sig The signature to check.
 * @return true if sig is exactly 64 bytes and its scalar component is
 *         less than the subgroup order; false otherwise.
 */
bool
ed25519Canonical(Slice sig) noexcept
{
    // The order of the prime-order subgroup of Ed25519 (L in RFC 8032),
    // in hexadecimal.
    static constexpr UInt256 ed25519SubgroupOrder{
        "1000000000000000000000000000000014DEF9DEA2F79CD65812631A5CF5D3ED"};

    if (sig.size() != 64)
        return false;

    // The second half of the signature is the scalar, in little-endian. It
    // is canonical only if it is strictly less than the subgroup order.
    std::array<std::uint8_t, UInt256::kBytes> scalar{};
    std::ranges::reverse_copy(sig + 32, scalar.begin());

    return UInt256::fromRaw(scalar) < ed25519SubgroupOrder;
}

Buffer
ed25519SignMessage(PublicKey const& pk, SecretKey const& sk, Slice const& m)
{
    Buffer b(64);
    ed25519_sign(m.data(), m.size(), sk.data(), pk.data() + 1, b.data());
    return b;
}

bool
ed25519VerifyMessage(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    if (!ed25519Canonical(sig))
        return false;

    // We prefix Ed25519 public keys with a 0xED byte to distinguish
    // them from secp256k1 keys, which we have to skip.
    return ed25519_sign_open(m.data(), m.size(), publicKey.data() + 1, sig.data()) == 0;
}

PublicKey
ed25519DerivePublic(SecretKey const& sk)
{
    unsigned char buf[33];
    buf[0] = 0xED;
    ed25519_publickey(sk.data(), &buf[1]);
    return PublicKey(Slice{buf, sizeof(buf)});
}

std::pair<PublicKey, SecretKey>
ed25519KeyPairFromSeed(Seed const& seed)
{
    auto const sk = generateSecretKey(KeyType::Ed25519, seed);
    return {ed25519DerivePublic(sk), sk};
}

}  // namespace

constinit KeyOperations const kEd25519Operations{
    .signDigest = nullptr,
    .verifyDigest = nullptr,
    .signMessage = &ed25519SignMessage,
    .verifyMessage = &ed25519VerifyMessage,
    .derivePublic = &ed25519DerivePublic,
    .keyPairFromSeed = &ed25519KeyPairFromSeed,
};

}  // namespace xrpl::detail
