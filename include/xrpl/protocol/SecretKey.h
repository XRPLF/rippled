#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/tokens.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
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
    // SLH-DSA-SHA2-128s secret keys are 64 bytes: SK.seed, SK.prf, PK.seed and PK.root.
    static constexpr std::size_t kSphincsSize = 64;

private:
    // Erases the `size` bytes of a heap block, then frees them.
    struct SecureDelete
    {
        std::size_t size = 0;

        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using HeapBytes = std::unique_ptr<std::uint8_t[], SecureDelete>;

    // The bytes of a key that is not 32 bytes, owned by this key alone, or null for a 32-byte key.
    // The deleter holds their size. They are on the heap so that a SecretKey stays small on the
    // stack.
    HeapBytes heap_;
    // The bytes of a secp256k1 or Ed25519 key; all zero for a key on the heap and after a move.
    std::uint8_t buf_[kSize]{};

public:
    using const_iterator = std::uint8_t const*;

    SecretKey() = delete;

    SecretKey(std::array<std::uint8_t, kSize> const& data);
    SecretKey(Slice const& slice);

    ~SecretKey();

    SecretKey(SecretKey const& other);
    SecretKey&
    operator=(SecretKey const& other);

    /**
     * Move a key, leaving the source as 32 zero bytes.
     *
     * A moved-from key may only be assigned to or destroyed.
     *
     * @param other the key to move from
     */
    SecretKey(SecretKey&& other) noexcept;

    /**
     * Move-assign a key, leaving the source as 32 zero bytes.
     *
     * The old bytes of this key are erased. Assigning a key to itself does nothing.
     *
     * @param other the key to move from
     * @return this key
     */
    SecretKey&
    operator=(SecretKey&& other) noexcept;

    bool
    operator==(SecretKey const&) = delete;
    bool
    operator!=(SecretKey const&) = delete;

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
        return heap_ ? heap_.get() : buf_;
    }

    [[nodiscard]] std::size_t
    size() const
    {
        return heap_ ? heap_.get_deleter().size : kSize;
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
        return data();
    }

    [[nodiscard]] const_iterator
    cbegin() const noexcept
    {
        return data();
    }

    [[nodiscard]] const_iterator
    end() const noexcept
    {
        return data() + size();
    }

    [[nodiscard]] const_iterator
    cend() const noexcept
    {
        return data() + size();
    }

private:
    // Copies the bytes of `slice` into a new heap block.
    static HeapBytes
    makeHeap(Slice const& slice);
};

// A SecretKey of any type is a pointer, a size and 32 bytes.
static_assert(sizeof(SecretKey) <= 48, "SecretKey must stay small");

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
 * A SLH-DSA key takes SK.seed, SK.prf and PK.seed, in that order, from the first 48 bytes of
 * SHAKE256 of the ASCII domain "XRPL SLH-DSA-SHA2-128s key" and the 16 seed bytes. A key from
 * randomSecretKey(KeyType::Sphincs) draws the 48 bytes at random.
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
 *     Falcon-512 secret key, or a SLH-DSA secret key that is not 64 bytes or whose PK.root does
 *     not match its SK.seed and PK.seed.
 */
PublicKey
derivePublicKey(KeyType type, SecretKey const& sk);

/**
 * The size of a secret key of a type.
 *
 * @param type The key type.
 * @return The size in bytes, or 0 for a value that is not a key type.
 */
[[nodiscard]] std::size_t
secretKeySize(KeyType type);

/**
 * Whether a size is the size of a secret key of a type this build has.
 *
 * @param size The size in bytes.
 * @return Whether a key type's secret key has `size` bytes.
 */
[[nodiscard]] bool
isSecretKeySize(std::size_t size);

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
 * This can be used with secp256k1, and with Falcon and SLH-DSA,
 * which sign the 32 digest bytes as their message. It cannot be
 * used with Ed25519, since Ed25519's security properties come, in
 * part, from how the message is hashed.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes, or a
 *     SLH-DSA key with a secret key that is not 64 bytes.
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
 * A SLH-DSA signature is 7856 bytes.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes, or a
 *     SLH-DSA key with a secret key that is not 64 bytes.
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
