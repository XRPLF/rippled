#pragma once

/*
 * SHRINCS (draft BIP SHRINCS/shrincs-bip f6ec72b) through the shrincs crate (crates/shrincs), with
 * an empty context. xrpld holds no stateful counter, so it signs only on the stateless path,
 * without added randomness; it verifies a signature of either path. The functions are in
 * src/libxrpl/protocol/detail/shrincs_keys.cpp, the one file that calls the crate.
 */

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace xrpl::detail {

/**
 * Size in bytes of a SHRINCS seed: sk_seed, sk_prf and pk_seed, 16 bytes each.
 */
constexpr std::size_t kShrincsSeedSize = 48;

/**
 * The two structure bytes (shape, depth) of the stateful tree of a SHRINCS key.
 */
using ShrincsStructure = std::array<std::uint8_t, 2>;

/**
 * The tree of an account key: unbalanced, depth 31, which allows 32 stateful signatures.
 */
constexpr ShrincsStructure kShrincsAccountStructure{0x00, 0x1F};

/**
 * The tree of a validator signing key: depth 0, which allows no stateful signature.
 */
constexpr ShrincsStructure kShrincsValidatorStructure{0x00, 0x00};

/**
 * Generate a SHRINCS secret key from a SHRINCS seed and a tree.
 *
 * @param shrincsSeed The kShrincsSeedSize-byte SHRINCS seed.
 * @param structure The structure bytes of the stateful tree.
 * @return The secret key sk_seed || sk_prf || pk_seed || sl_root || structure || sf_root,
 *     SecretKey::kShrincsSize bytes.
 */
[[nodiscard]] SecretKey
shrincsSecretKey(Slice const& shrincsSeed, ShrincsStructure const& structure);

/**
 * Generate the SHRINCS secret key of a Seed in a role: its SHRINCS seed is the first
 * kShrincsSeedSize bytes of SHA-512 of the ASCII role tag and the 16 seed bytes.
 *
 * @param roleTag The role tag, hashed with no length byte and no terminator.
 * @param seed The seed.
 * @param structure The structure bytes of the stateful tree.
 * @return The secret key.
 */
[[nodiscard]] SecretKey
shrincsSecretKey(std::string_view roleTag, Seed const& seed, ShrincsStructure const& structure);

/**
 * Sign a message with a SHRINCS secret key on the stateless path. The signature is deterministic.
 *
 * @param sk The secret key.
 * @param m The message.
 * @return The signature, PublicKey::kShrincsStatelessSignatureSize bytes.
 * @throws std::invalid_argument when `sk` is not SecretKey::kShrincsSize bytes or its structure
 *     bytes are invalid.
 */
[[nodiscard]] Buffer
shrincsSign(SecretKey const& sk, Slice const& m);

/**
 * Verify a SHRINCS signature of either path on a message.
 *
 * @param publicKey A key whose type is KeyType::Shrincs.
 * @param m The message.
 * @param sig The signature.
 * @return false when `sig` is neither PublicKey::kShrincsMinSignatureSize to
 *     kShrincsMaxStatefulSignatureSize bytes nor exactly kShrincsStatelessSignatureSize bytes, or
 *     does not verify.
 */
[[nodiscard]] bool
shrincsVerify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept;

/**
 * Compute the public key of a SHRINCS secret key. The secret key is generated again from its first
 * kShrincsSeedSize bytes and its structure bytes, and must equal the one given.
 *
 * @param sk The secret key.
 * @return The public key: kShrincsPublicKeyHeader, pk_seed, sl_root and sf_root.
 * @throws std::invalid_argument when `sk` is not SecretKey::kShrincsSize bytes or differs from the
 *     one generated again.
 */
[[nodiscard]] PublicKey
shrincsPublicKey(SecretKey const& sk);

}  // namespace xrpl::detail
