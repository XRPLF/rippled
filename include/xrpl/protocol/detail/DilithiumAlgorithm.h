#pragma once

#include <cstddef>
#include <cstdint>

namespace xrpl::detail {

/**
 * Size in bytes of an ML-DSA-44 public key.
 */
inline constexpr std::size_t kDilithiumPublicKeySize = 1312;

/**
 * Size in bytes of an ML-DSA-44 secret key (FIPS 204; the earlier round-3
 * draft was 2528).
 */
inline constexpr std::size_t kDilithiumSecretKeySize = 2560;

/**
 * Size in bytes of an ML-DSA-44 signature.
 */
inline constexpr std::size_t kDilithiumSignatureSize = 2420;

/**
 * Make an ML-DSA-44 key pair from a seed, as FIPS 204 ML-DSA.KeyGen_internal
 * does.
 *
 * @param pk Receives the public key: kDilithiumPublicKeySize bytes.
 * @param sk Receives the secret key: kDilithiumSecretKeySize bytes.
 * @param xi The seed: 32 bytes.
 */
void
dilithiumKeypairFromSeed(std::uint8_t* pk, std::uint8_t* sk, std::uint8_t const* xi);

/**
 * Make an ML-DSA-44 key pair from the bytes of xrpl::cryptoPrng().
 *
 * @param pk Receives the public key: kDilithiumPublicKeySize bytes.
 * @param sk Receives the secret key: kDilithiumSecretKeySize bytes.
 */
void
dilithiumRandomKeypair(std::uint8_t* pk, std::uint8_t* sk);

}  // namespace xrpl::detail
