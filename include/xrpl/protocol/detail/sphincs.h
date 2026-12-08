#pragma once

/*
 * SLH-DSA-SHA2-128s (FIPS 205, Section 11, Table 2) on slhdsa-c: the pure variant with an empty
 * context. It is not round-3 SPHINCS+, whose signatures differ. The key type is named "sphincs"
 * after the family, as "falcon" names Falcon-512. The functions are in
 * src/libxrpl/protocol/detail/sphincs_keys.cpp, the one file that calls slhdsa-c.
 */

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace xrpl::detail {

/**
 * Size in bytes of the seed of a SLH-DSA-SHA2-128s key: SK.seed, SK.prf and PK.seed, 16 bytes
 * each.
 */
constexpr std::size_t kSphincsSeedSize = 48;

/**
 * Generate a SLH-DSA-SHA2-128s secret key from a seed, as FIPS 205 slh_keygen_internal does.
 *
 * @param seed SK.seed, SK.prf and PK.seed, in that order.
 * @return The secret key SK.seed || SK.prf || PK.seed || PK.root, SecretKey::kSphincsSize bytes.
 */
[[nodiscard]] SecretKey
sphincsSecretKey(std::array<std::uint8_t, kSphincsSeedSize> const& seed);

/**
 * Sign a message with a SLH-DSA-SHA2-128s secret key. Signing is hedged: it draws 16 random bytes
 * from cryptoPrng(), so two signatures of one message differ.
 *
 * @param sk The secret key.
 * @param m The message.
 * @return The signature, PublicKey::kSphincsSignatureSize bytes.
 * @throws std::invalid_argument when `sk` is not SecretKey::kSphincsSize bytes.
 */
[[nodiscard]] Buffer
sphincsSign(SecretKey const& sk, Slice const& m);

/**
 * Verify a SLH-DSA-SHA2-128s signature on a message.
 *
 * @param publicKey A key whose type is KeyType::Sphincs.
 * @param m The message.
 * @param sig The signature.
 * @return false when `sig` is not exactly PublicKey::kSphincsSignatureSize bytes or does not
 *     verify.
 */
[[nodiscard]] bool
sphincsVerify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept;

/**
 * Compute the public key of a SLH-DSA-SHA2-128s secret key. PK.root is computed again from
 * SK.seed and PK.seed and must equal the PK.root the secret key holds: the check of a private
 * key by regeneration that FIPS 205 describes.
 *
 * @param sk The secret key.
 * @return The public key: kSphincsPublicKeyHeader, PK.seed and PK.root.
 * @throws std::invalid_argument when `sk` is not SecretKey::kSphincsSize bytes or its PK.root
 *     differs from the one computed.
 */
[[nodiscard]] PublicKey
sphincsPublicKey(SecretKey const& sk);

}  // namespace xrpl::detail
