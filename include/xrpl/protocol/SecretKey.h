#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/SecretKeyBytes.h>
#include <xrpl/protocol/tokens.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

/**
 * A secret key.
 */
class SecretKey
{
public:
    // ed25519 and secp256k1 secret keys are 32 bytes.
    static constexpr std::size_t kSize = 32;
    // Falcon-512 secret keys are 1281 bytes: the header byte 0x59, f, g and F.
    static constexpr std::size_t kFalconSize = 1281;

private:
    detail::SecretKeyBytes bytes_;

public:
    using const_iterator = std::uint8_t const*;

    SecretKey() = delete;
    SecretKey(SecretKey const&) = default;
    SecretKey&
    operator=(SecretKey const&) = default;

    bool
    operator==(SecretKey const&) = delete;
    bool
    operator!=(SecretKey const&) = delete;

    SecretKey(std::array<std::uint8_t, kSize> const& data);
    SecretKey(Slice const& slice);

    /**
     * Exchange the bytes of two keys.
     *
     * @param other the key to exchange with
     */
    void
    swap(SecretKey& other) noexcept;

    [[nodiscard]] std::uint8_t const*
    data() const
    {
        return bytes_.data();
    }

    [[nodiscard]] std::size_t
    size() const
    {
        return bytes_.size();
    }

    /**
     * Convert the secret key to a hexadecimal string.
     *
     * @note The operator<< function is deliberately omitted
     * to avoid accidental exposure of secret key material.
     */
    [[nodiscard]] std::string
    toString() const;

    [[nodiscard]] const_iterator
    begin() const noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] const_iterator
    cbegin() const noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] const_iterator
    end() const noexcept
    {
        return bytes_.data() + bytes_.size();
    }

    [[nodiscard]] const_iterator
    cend() const noexcept
    {
        return bytes_.data() + bytes_.size();
    }
};

bool
operator==(SecretKey const& lhs, SecretKey const& rhs) = delete;

bool
operator!=(SecretKey const& lhs, SecretKey const& rhs) = delete;

//------------------------------------------------------------------------------

/**
 * Parse a secret key
 */
template <>
std::optional<SecretKey>
parseBase58(TokenType type, std::string const& s);

inline std::string
toBase58(TokenType type, SecretKey const& sk)
{
    return encodeBase58Token(type, sk.data(), sk.size());
}

/**
 * Create a secret key using secure random numbers.
 */
SecretKey
randomSecretKey();

/**
 * Create a secret key of a type using secure random numbers.
 *
 * @param type the type of key to create
 * @return the secret key
 */
SecretKey
randomSecretKey(KeyType type);

/**
 * Generate a new secret key deterministically.
 *
 * A Falcon key is generated from a SHAKE256 stream that absorbs the ASCII domain
 * "XRPL Falcon-512 key" and the 16 seed bytes, so it has at most 128 bits of seed entropy. A key
 * from randomSecretKey(KeyType::Falcon) draws 48 random bytes.
 *
 * @param type the type of key to generate
 * @param seed the seed the key is derived from
 * @return the secret key
 */
SecretKey
generateSecretKey(KeyType type, Seed const& seed);

/**
 * Derive the public key from a secret key.
 *
 * @throws std::invalid_argument for a Falcon secret key that is not 1281 bytes or is not a
 *     Falcon-512 secret key.
 */
PublicKey
derivePublicKey(KeyType type, SecretKey const& sk);

/**
 * Derive the public key from a secret key that was read from configuration or storage.
 *
 * @param type The key type.
 * @param sk The secret key.
 * @return The public key, or nullopt for a secret key derivePublicKey refuses.
 */
[[nodiscard]] std::optional<PublicKey>
tryDerivePublicKey(KeyType type, SecretKey const& sk);

/**
 * Generate a key pair deterministically.
 *
 * This algorithm is specific to the XRPL:
 *
 * For secp256k1 key pairs, the seed is converted
 * to a Generator and used to compute the key pair
 * corresponding to ordinal 0 for the generator.
 */
std::pair<PublicKey, SecretKey>
generateKeyPair(KeyType type, Seed const& seed);

/**
 * Create a key pair using secure random numbers.
 */
std::pair<PublicKey, SecretKey>
randomKeyPair(KeyType type);

/**
 * Generate a signature for a message digest.
 * This can be used with secp256k1, and with Falcon, which signs
 * the 32 digest bytes as its message. It cannot be used with
 * Ed25519, since Ed25519's security properties come, in part,
 * from how the message is hashed.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes.
 */
/** @{ */
Buffer
signDigest(PublicKey const& pk, SecretKey const& sk, UInt256 const& digest);

inline Buffer
signDigest(KeyType type, SecretKey const& sk, UInt256 const& digest)
{
    return signDigest(derivePublicKey(type, sk), sk, digest);
}
/** @} */

/**
 * Generate a signature for a message.
 * With secp256k1 signatures, the data is first hashed with
 * SHA512-Half, and the resulting digest is signed.
 * A Falcon signature is the padded form, PublicKey::kFalconSignatureSize bytes.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes.
 */
/** @{ */
Buffer
sign(PublicKey const& pk, SecretKey const& sk, Slice const& message);

inline Buffer
sign(KeyType type, SecretKey const& sk, Slice const& message)
{
    return sign(derivePublicKey(type, sk), sk, message);
}
/** @} */

}  // namespace xrpl
