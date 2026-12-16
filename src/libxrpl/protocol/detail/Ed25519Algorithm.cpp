#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <ed25519.h>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace xrpl::detail {

namespace {

bool
canonical(Slice const& sig)
{
    if (sig.size() != 64)
        return false;
    // Big-endian Order, the Ed25519 subgroup order
    // NOLINTNEXTLINE(readability-identifier-naming)
    std::uint8_t const Order[] = {
        0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0xDE, 0xF9, 0xDE, 0xA2, 0xF7,
        0x9C, 0xD6, 0x58, 0x12, 0x63, 0x1A, 0x5C, 0xF5, 0xD3, 0xED,
    };
    // Take the second half of signature
    // and byte-reverse it to big-endian.
    auto const le = sig.data() + 32;
    std::uint8_t S[32];  // NOLINT(readability-identifier-naming)
    std::reverse_copy(le, le + 32, S);
    // Must be less than Order
    return std::lexicographical_compare(S, S + 32, Order, Order + 32);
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
    if (!canonical(sig))
        return false;

    // We internally prefix Ed25519 keys with a 0xED
    // byte to distinguish them from secp256k1 keys
    // so when verifying the signature, we need to
    // first strip that prefix.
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
