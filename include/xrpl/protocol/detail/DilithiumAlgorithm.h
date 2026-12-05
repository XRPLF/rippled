#pragma once

#include <cstdint>

namespace xrpl::detail {

/**
 * Make an ML-DSA-44 key pair from a seed, as FIPS 204 ML-DSA.KeyGen_internal
 * does.
 *
 * @param pk Receives the public key: PublicKey::kDilithiumSize bytes.
 * @param sk Receives the secret key: SecretKey::kDilithiumSize bytes.
 * @param xi The seed: 32 bytes.
 */
void
dilithiumKeypairFromSeed(std::uint8_t* pk, std::uint8_t* sk, std::uint8_t const* xi);

/**
 * Make an ML-DSA-44 key pair from the bytes of xrpl::cryptoPrng().
 *
 * @param pk Receives the public key: PublicKey::kDilithiumSize bytes.
 * @param sk Receives the secret key: SecretKey::kDilithiumSize bytes.
 */
void
dilithiumRandomKeypair(std::uint8_t* pk, std::uint8_t* sk);

}  // namespace xrpl::detail
