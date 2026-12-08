#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

struct evp_pkey_st;  // NOLINT(readability-identifier-naming)

namespace xrpl {

/**
 * The two ML-KEM parameter sets of FIPS 203 in use.
 */
enum class MLKEMVariant { MLKEM768, MLKEM1024 };

/**
 * Bytes of an ML-KEM shared secret, and of every key the helpers below take or derive.
 */
constexpr std::size_t kMLKEMSharedSecretSize = 32;

/**
 * Bytes of the seed (d || z) that fixes an ML-KEM key pair.
 */
constexpr std::size_t kMLKEMSeedSize = 64;

/**
 * Bytes of an AES-256-GCM nonce and tag.
 */
constexpr std::size_t kAesGcmNonceSize = 12;
constexpr std::size_t kAesGcmTagSize = 16;

using SymmetricKey = std::array<std::uint8_t, kMLKEMSharedSecretSize>;
using AesGcmNonce = std::array<std::uint8_t, kAesGcmNonceSize>;

/**
 * Bytes of an encapsulation key: 1,184 for ML-KEM-768, 1,568 for ML-KEM-1024.
 */
[[nodiscard]] constexpr std::size_t
mlkemEncapsulationKeySize(MLKEMVariant variant)
{
    return variant == MLKEMVariant::MLKEM768 ? 1184 : 1568;
}

/**
 * Bytes of a ciphertext: 1,088 for ML-KEM-768, 1,568 for ML-KEM-1024.
 */
[[nodiscard]] constexpr std::size_t
mlkemCiphertextSize(MLKEMVariant variant)
{
    return variant == MLKEMVariant::MLKEM768 ? 1088 : 1568;
}

/**
 * An ML-KEM decapsulation key and its encapsulation key, held by OpenSSL.
 *
 * Move-only; OpenSSL clears the private key when the pair is destroyed.
 */
class MLKEMKeyPair
{
public:
    /**
     * A fresh key pair from OpenSSL's random source. Throws if OpenSSL fails.
     */
    [[nodiscard]] static MLKEMKeyPair
    generate(MLKEMVariant variant);

    /**
     * The key pair FIPS 203 ML-KEM.KeyGen_internal gives for a seed.
     *
     * @param seed exactly kMLKEMSeedSize bytes, d then z.
     * @throws std::invalid_argument for a seed of another size.
     */
    [[nodiscard]] static MLKEMKeyPair
    fromSeed(MLKEMVariant variant, Slice seed);

    MLKEMKeyPair(MLKEMKeyPair&&) noexcept;
    MLKEMKeyPair&
    operator=(MLKEMKeyPair&&) noexcept;
    MLKEMKeyPair(MLKEMKeyPair const&) = delete;
    MLKEMKeyPair&
    operator=(MLKEMKeyPair const&) = delete;
    ~MLKEMKeyPair();

    [[nodiscard]] MLKEMVariant
    variant() const
    {
        return variant_;
    }

    /**
     * The encapsulation key, mlkemEncapsulationKeySize(variant()) bytes.
     */
    [[nodiscard]] Buffer
    encapsulationKey() const;

    /**
     * The shared secret of a ciphertext.
     *
     * @return nullopt when the ciphertext is not mlkemCiphertextSize(variant()) bytes. A
     *     ciphertext of the right size that was changed gives a different secret (FIPS 203
     *     implicit rejection), not an error.
     */
    [[nodiscard]] std::optional<SymmetricKey>
    decapsulate(Slice ciphertext) const;

private:
    struct Deleter
    {
        void
        operator()(evp_pkey_st* key) const;
    };

    MLKEMKeyPair(MLKEMVariant variant, evp_pkey_st* key);

    MLKEMVariant variant_;
    std::unique_ptr<evp_pkey_st, Deleter> key_;
};

/**
 * A ciphertext and the shared secret it carries.
 */
struct MLKEMEncapsulation
{
    Buffer ciphertext;
    SymmetricKey sharedSecret{};
};

/**
 * Whether bytes are an encapsulation key OpenSSL imports: the size of the variant and the
 * FIPS 203 modulus check.
 */
[[nodiscard]] bool
mlkemKeyValid(MLKEMVariant variant, Slice encapsulationKey);

/**
 * Encapsulates a fresh shared secret to an encapsulation key.
 *
 * @return nullopt when the key fails mlkemKeyValid.
 */
[[nodiscard]] std::optional<MLKEMEncapsulation>
mlkemEncapsulate(MLKEMVariant variant, Slice encapsulationKey);

/**
 * HKDF-SHA256 (RFC 5869) of ikm with salt and info, 32 bytes. Throws if OpenSSL fails.
 */
[[nodiscard]] SymmetricKey
hkdfSha256(Slice salt, Slice ikm, std::string_view info);

/**
 * AES-256-GCM with no associated data; the result is the ciphertext then the 16-byte tag.
 */
[[nodiscard]] Buffer
aes256GcmSeal(SymmetricKey const& key, AesGcmNonce const& nonce, Slice plaintext);

/**
 * Opens what aes256GcmSeal gave.
 *
 * @return nullopt when the tag does not match the key, the nonce and the bytes, or when
 *     sealed is shorter than the tag.
 */
[[nodiscard]] std::optional<Buffer>
aes256GcmOpen(SymmetricKey const& key, AesGcmNonce const& nonce, Slice sealed);

}  // namespace xrpl
