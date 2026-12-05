#pragma once

#include <xrpl/protocol/KeyAlgorithm.h>

#include <cstdint>

namespace xrpl::detail {

// The operations of each row of key_algorithms.macro. A row named `Foo` is
// defined as `kFooOperations` in src/libxrpl/protocol/detail/FooAlgorithm.cpp.

#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM

#define KEY_ALGORITHM(type, ...) extern KeyOperations const k##type##Operations;

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#pragma pop_macro("KEY_ALGORITHM")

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
