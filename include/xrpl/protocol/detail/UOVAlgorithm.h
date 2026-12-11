#pragma once

#include <xrpl/basics/Slice.h>

#include <cstddef>
#include <cstdint>

namespace xrpl::detail {

// The sizes of pqov's packed structures for OV(256,119,45)-pkc.

/**
 * The size of a compressed public key (pqov's cpk_t), in bytes.
 */
inline constexpr std::size_t kUovIpCpkBytes = 46591;
/**
 * The size of an expanded public key (pqov's pk_t), in bytes.
 */
inline constexpr std::size_t kUovIpPkBytes = 321300;
/**
 * The size of an expanded secret key (pqov's sk_t), in bytes.
 */
inline constexpr std::size_t kUovIpSkBytes = 278087;

/**
 * Make a UovIp key pair from a seed.
 *
 * @param cpk Receives the compressed public key: kUovIpCpkBytes bytes.
 * @param sk Receives the expanded secret key: kUovIpSkBytes bytes.
 * @param seed The secret seed: 32 bytes.
 * @return Whether pqov made the key pair.
 */
[[nodiscard]] bool
uovKeypairFromSeed(std::uint8_t* cpk, std::uint8_t* sk, std::uint8_t const* seed) noexcept;

/**
 * Expand the secret key of a seed.
 *
 * @param sk Receives the expanded secret key: kUovIpSkBytes bytes.
 * @param seed The secret seed: 32 bytes.
 * @return Whether pqov expanded the key.
 */
[[nodiscard]] bool
uovExpandSecretKey(std::uint8_t* sk, std::uint8_t const* seed) noexcept;

/**
 * Sign a message. The signature has a random salt, so two calls with the
 * same arguments give different signatures.
 *
 * @param sig Receives the signature: 135 bytes.
 * @param sk The expanded secret key: kUovIpSkBytes bytes.
 * @param msg The message.
 * @return Whether pqov made the signature.
 */
[[nodiscard]] bool
uovSign(std::uint8_t* sig, std::uint8_t const* sk, Slice const& msg) noexcept;

/**
 * Expand a compressed public key.
 *
 * @param pk Receives the expanded public key: kUovIpPkBytes bytes.
 * @param cpk The compressed public key: kUovIpCpkBytes bytes.
 * @return Whether pqov expanded the key.
 */
[[nodiscard]] bool
uovExpandPublicKey(std::uint8_t* pk, std::uint8_t const* cpk) noexcept;

/**
 * Verify a signature of a message.
 *
 * @param pk The expanded public key: kUovIpPkBytes bytes.
 * @param msg The message.
 * @param sig The signature: 135 bytes.
 * @return Whether pqov accepts the signature.
 */
[[nodiscard]] bool
uovVerify(std::uint8_t const* pk, Slice const& msg, std::uint8_t const* sig) noexcept;

/**
 * Name of the pqov implementation this process uses: "avx2", "neon" or
 * "portable". It is chosen at the first use, from what the CPU supports.
 *
 * @return The name.
 */
[[nodiscard]] char const*
uovImplementationName() noexcept;

}  // namespace xrpl::detail
