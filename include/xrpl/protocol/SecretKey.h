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
    // Dilithium secret keys are 2560 bytes (FIPS 204 ML-DSA-44; the earlier
    // round-3 draft was 2528). SecretKey.cpp asserts this against the
    // library's CRYPTO_SECRETKEYBYTES.
    static constexpr std::size_t kDilithiumSize = 2560;
    // Falcon-512 secret keys are 1281 bytes: the header byte 0x59, f, g and F.
    static constexpr std::size_t kFalconSize = 1281;
    // SHRINCS secret keys are 82 bytes: sk_seed, sk_prf, pk_seed, sl_root, the two structure bytes
    // of the stateful tree and sf_root.
    static constexpr std::size_t kShrincsSize = 82;
    // SLH-DSA-SHA2-128s secret keys are 64 bytes: SK.seed, SK.prf, PK.seed and PK.root.
    static constexpr std::size_t kSphincsSize = 64;
    // ML-DSA-65 secret keys are 4032 bytes (FIPS 204): rho, K, tr, s1, s2 and t0.
    static constexpr std::size_t kMLDSA65Size = 4032;

private:
    // Erases the kDilithiumSize bytes of a Dilithium key, then frees them.
    struct SecureDelete
    {
        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using DilithiumBytes = std::unique_ptr<std::uint8_t[], SecureDelete>;

    // Erases the kFalconSize bytes of a Falcon key, then frees them.
    struct FalconSecureDelete
    {
        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using FalconBytes = std::unique_ptr<std::uint8_t[], FalconSecureDelete>;

    // Erases the kShrincsSize bytes of a SHRINCS key, then frees them.
    struct ShrincsSecureDelete
    {
        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using ShrincsBytes = std::unique_ptr<std::uint8_t[], ShrincsSecureDelete>;

    // Erases the kSphincsSize bytes of a SLH-DSA key, then frees them.
    struct SphincsSecureDelete
    {
        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using SphincsBytes = std::unique_ptr<std::uint8_t[], SphincsSecureDelete>;

    // Erases the kMLDSA65Size bytes of an ML-DSA-65 key, then frees them.
    struct MLDSA65SecureDelete
    {
        void
        operator()(std::uint8_t* p) const noexcept;
    };

    using MLDSA65Bytes = std::unique_ptr<std::uint8_t[], MLDSA65SecureDelete>;

    // The bytes of a Dilithium key, owned by this key alone, or null for a 32-byte key. They are
    // on the heap so that a SecretKey stays small on the stack.
    DilithiumBytes dilithium_;
    // The bytes of a Falcon key, owned by this key alone, or null for every other key.
    FalconBytes falcon_;
    // The bytes of a SHRINCS key, owned by this key alone, or null for every other key.
    ShrincsBytes shrincs_;
    // The bytes of a SLH-DSA key, owned by this key alone, or null for every other key.
    SphincsBytes sphincs_;
    // The bytes of an ML-DSA-65 key, owned by this key alone, or null for every other key.
    MLDSA65Bytes mldsa65_;
    // The bytes of a secp256k1 or Ed25519 key; all zero for a Dilithium key and after a move.
    std::uint8_t buf_[kSize]{};

public:
    using const_iterator = std::uint8_t const*;

    SecretKey() = delete;

    SecretKey(std::array<std::uint8_t, kSize> const& data);
    SecretKey(std::array<std::uint8_t, kDilithiumSize> const& data);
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
        if (shrincs_)
            return shrincs_.get();
        if (sphincs_)
            return sphincs_.get();
        if (mldsa65_)
            return mldsa65_.get();
        if (falcon_)
            return falcon_.get();
        return dilithium_ ? dilithium_.get() : buf_;
    }

    [[nodiscard]] std::size_t
    size() const
    {
        if (shrincs_)
            return kShrincsSize;
        if (sphincs_)
            return kSphincsSize;
        if (mldsa65_)
            return kMLDSA65Size;
        if (falcon_)
            return kFalconSize;
        return dilithium_ ? kDilithiumSize : kSize;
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
    // Copies kDilithiumSize bytes into a new heap block.
    static DilithiumBytes
    makeDilithium(std::uint8_t const* bytes);

    // Copies kFalconSize bytes into a new heap block.
    static FalconBytes
    makeFalcon(std::uint8_t const* bytes);

    // Copies kShrincsSize bytes into a new heap block.
    static ShrincsBytes
    makeShrincs(std::uint8_t const* bytes);

    // Copies kSphincsSize bytes into a new heap block.
    static SphincsBytes
    makeSphincs(std::uint8_t const* bytes);

    // Copies kMLDSA65Size bytes into a new heap block.
    static MLDSA65Bytes
    makeMLDSA65(std::uint8_t const* bytes);
};

// A SecretKey of any type is a pointer and 32 bytes.
// The pointer of a Falcon key is a second pointer.
// The pointer of a SHRINCS key is a third.
// The pointer of a SLH-DSA key is a fourth.
// The pointer of an ML-DSA-65 key is a fifth.
static_assert(sizeof(SecretKey) <= 72, "SecretKey must stay small");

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
 * Create a secret key using secure random numbers.
 */
SecretKey
randomSecretKey(KeyType type);

/**
 * Generate a new secret key deterministically.
 *
 * A Dilithium key takes its 32-byte ML-DSA seed from the SHA-512 half of the
 * 16-byte Seed, so it has at most 128 bits of seed entropy: NIST category 1
 * against Grover search, below the category 2 of ML-DSA-44. A key from
 * randomSecretKey(KeyType::Dilithium) has the full 256 bits.
 *
 * A Falcon key is generated from a SHAKE256 stream that absorbs the ASCII
 * domain "XRPL Falcon-512 key" and the 16 seed bytes, so it has at most 128
 * bits of seed entropy.
 *
 * A SHRINCS key is an account key: its SHRINCS seed is the first 48 bytes of SHA-512 of the ASCII
 * role tag "XRPL SHRINCS account" and the 16 seed bytes, and its stateful tree is unbalanced with
 * depth 31 (structure bytes 0x00 0x1F). A key from randomSecretKey(KeyType::Shrincs) draws the
 * SHRINCS seed at random and has the same tree.
 *
 * A SLH-DSA key takes SK.seed, SK.prf and PK.seed, in that order, from the first 48 bytes of
 * SHAKE256 of the ASCII domain "XRPL SLH-DSA-SHA2-128s key" and the 16 seed bytes. A key from
 * randomSecretKey(KeyType::Sphincs) draws the 48 bytes at random.
 *
 * An ML-DSA-65 key takes its 32-byte ML-DSA seed from the SHA-512 half of the 16-byte Seed, as a
 * Dilithium key does, so it has at most 128 bits of seed entropy. A key from
 * randomSecretKey(KeyType::MLDSA65) has the full 256 bits.
 *
 * @param type the type of key to generate
 * @param seed the seed the key is derived from
 * @return the secret key
 */
SecretKey
generateSecretKey(KeyType type, Seed const& seed);

/**
 * Generate the secret key of a validator signing key deterministically.
 *
 * The key is generateSecretKey(type, seed), except for a SHRINCS key: its SHRINCS seed is the
 * first 48 bytes of SHA-512 of the ASCII role tag "XRPL SHRINCS validator signing" and the 16
 * seed bytes, and its tree is the one of shrincsValidatorSecretKey.
 *
 * @param type the type of key to generate
 * @param seed the seed the key is derived from
 * @return the secret key
 */
SecretKey
generateValidatorSecretKey(KeyType type, Seed const& seed);

/**
 * Generate the SHRINCS secret key of a validator signing key from its SHRINCS seed.
 *
 * The stateful tree has depth 0 (structure bytes 0x00 0x00), which allows no stateful signature,
 * so the key signs only on the stateless path.
 *
 * @param shrincsSeed the 48-byte SHRINCS seed, as a validator token holds it
 * @return the secret key, or std::nullopt when `shrincsSeed` is not 48 bytes
 */
std::optional<SecretKey>
shrincsValidatorSecretKey(Slice const& shrincsSeed);

/**
 * Derive the public key from a secret key.
 *
 * @throws std::invalid_argument for a Dilithium secret key that is not 2560 bytes, or whose tr
 *     is not H(pk, 64).
 * @throws std::invalid_argument for a Falcon secret key that is not 1281 bytes or is not a
 *     Falcon-512 secret key.
 * @throws std::invalid_argument for a SHRINCS secret key that is not 82 bytes, or whose roots do
 *     not match its first 48 bytes and structure bytes.
 * @throws std::invalid_argument for a SLH-DSA secret key that is not 64 bytes, or whose PK.root
 *     is not the one its SK.seed and PK.seed give.
 * @throws std::invalid_argument for an ML-DSA-65 secret key that is not 4032 bytes, or whose tr
 *     is not H(pk, 64).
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
 *
 * For uov, the secret key is the 32 byte seed pq::seedFromFamilySeed gives,
 * and the public key is the 21 byte account reference of the key made from
 * it, the SigningPubKey an account signs with.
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
 * This can only be used with secp256k1 and a uov validator
 * reference (with the key's 32 byte seed as `sk`), since Ed25519's
 * security properties come, in part, from how the message
 * is hashed.
 *
 * @throws std::invalid_argument for a Dilithium key with a secret key that is not 2560 bytes.
 *
 * A Falcon key signs the 32 digest bytes as its message.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes.
 *
 * A SHRINCS key signs the 32 digest bytes as its message too, on the stateless path.
 *
 * @throws std::invalid_argument for a SHRINCS key with a secret key that is not 82 bytes.
 *
 * A SLH-DSA key signs the 32 digest bytes as its message too.
 *
 * @throws std::invalid_argument for a SLH-DSA key with a secret key that is not 64 bytes.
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
 * SHA512-Half, and the resulting digest is signed. With a uov
 * reference, `sk` is the key's 32 byte seed.
 *
 * @throws std::invalid_argument for a Dilithium key with a secret key that is not 2560 bytes.
 *
 * A Falcon signature is the padded form, PublicKey::kFalconSignatureSize bytes.
 *
 * @throws std::invalid_argument for a Falcon key with a secret key that is not 1281 bytes.
 *
 * A SHRINCS signature is the PublicKey::kShrincsStatelessSignatureSize-byte stateless signature
 * of the SHA512-Half of the data.
 *
 * @throws std::invalid_argument for a SHRINCS key with a secret key that is not 82 bytes.
 *
 * A SLH-DSA signature is hedged and PublicKey::kSphincsSignatureSize bytes.
 *
 * @throws std::invalid_argument for a SLH-DSA key with a secret key that is not 64 bytes.
 *
 * An ML-DSA-65 signature is hedged, has an empty context and is PublicKey::kMLDSA65SignatureSize
 * bytes.
 *
 * @throws std::invalid_argument for an ML-DSA-65 key with a secret key that is not 4032 bytes.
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
