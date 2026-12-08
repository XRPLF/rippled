#include <xrpl/crypto/MLKEM.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/contract.h>
#include <xrpl/crypto/secure_erase.h>

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace xrpl {

namespace {

char const*
algorithmName(MLKEMVariant variant)
{
    return variant == MLKEMVariant::MLKEM768 ? "ML-KEM-768" : "ML-KEM-1024";
}

struct PKeyCtxDeleter
{
    void
    operator()(EVP_PKEY_CTX* ctx) const
    {
        EVP_PKEY_CTX_free(ctx);
    }
};
using PKeyCtx = std::unique_ptr<EVP_PKEY_CTX, PKeyCtxDeleter>;

struct PKeyDeleter
{
    void
    operator()(EVP_PKEY* key) const
    {
        EVP_PKEY_free(key);
    }
};
using PKey = std::unique_ptr<EVP_PKEY, PKeyDeleter>;

struct CipherCtxDeleter
{
    void
    operator()(EVP_CIPHER_CTX* ctx) const
    {
        EVP_CIPHER_CTX_free(ctx);
    }
};
using CipherCtx = std::unique_ptr<EVP_CIPHER_CTX, CipherCtxDeleter>;

EVP_PKEY*
generateKey(MLKEMVariant variant, Slice seed)
{
    PKeyCtx const ctx(EVP_PKEY_CTX_new_from_name(nullptr, algorithmName(variant), nullptr));
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1)
        Throw<std::runtime_error>("ML-KEM key generation setup failed");

    if (!seed.empty())
    {
        // OSSL_PARAM takes a non-const pointer, so the seed is copied.
        Buffer seedCopy(seed.data(), seed.size());
        std::array<OSSL_PARAM, 2> params = {
            OSSL_PARAM_construct_octet_string(
                OSSL_PKEY_PARAM_ML_KEM_SEED, seedCopy.data(), seedCopy.size()),
            OSSL_PARAM_construct_end()};
        int const ok = EVP_PKEY_CTX_set_params(ctx.get(), params.data());
        secureErase(seedCopy.data(), seedCopy.size());
        if (ok != 1)
            Throw<std::runtime_error>("ML-KEM key generation seed refused");
    }

    EVP_PKEY* key = nullptr;
    if (EVP_PKEY_generate(ctx.get(), &key) != 1)
        Throw<std::runtime_error>("ML-KEM key generation failed");
    return key;
}

PKey
importKey(MLKEMVariant variant, Slice encapsulationKey)
{
    if (encapsulationKey.size() != mlkemEncapsulationKeySize(variant))
        return {};
    return PKey(EVP_PKEY_new_raw_public_key_ex(
        nullptr,
        algorithmName(variant),
        nullptr,
        encapsulationKey.data(),
        encapsulationKey.size()));
}

}  // namespace

void
MLKEMKeyPair::Deleter::operator()(EVP_PKEY* key) const
{
    EVP_PKEY_free(key);
}

MLKEMKeyPair::MLKEMKeyPair(MLKEMVariant variant, EVP_PKEY* key) : variant_(variant), key_(key)
{
}

MLKEMKeyPair::MLKEMKeyPair(MLKEMKeyPair&&) noexcept = default;

MLKEMKeyPair&
MLKEMKeyPair::operator=(MLKEMKeyPair&&) noexcept = default;

MLKEMKeyPair::~MLKEMKeyPair() = default;

MLKEMKeyPair
MLKEMKeyPair::generate(MLKEMVariant variant)
{
    return {variant, generateKey(variant, Slice{})};
}

MLKEMKeyPair
MLKEMKeyPair::fromSeed(MLKEMVariant variant, Slice seed)
{
    if (seed.size() != kMLKEMSeedSize)
        Throw<std::invalid_argument>("ML-KEM seed must be 64 bytes");
    return {variant, generateKey(variant, seed)};
}

Buffer
MLKEMKeyPair::encapsulationKey() const
{
    Buffer key(mlkemEncapsulationKeySize(variant_));
    std::size_t size = key.size();
    if (EVP_PKEY_get_raw_public_key(key_.get(), key.data(), &size) != 1 || size != key.size())
        Throw<std::runtime_error>("ML-KEM encapsulation key export failed");
    return key;
}

std::optional<SymmetricKey>
MLKEMKeyPair::decapsulate(Slice ciphertext) const
{
    if (ciphertext.size() != mlkemCiphertextSize(variant_))
        return std::nullopt;

    PKeyCtx const ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, key_.get(), nullptr));
    std::optional<SymmetricKey> secret(std::in_place);
    std::size_t size = secret->size();
    if (!ctx || EVP_PKEY_decapsulate_init(ctx.get(), nullptr) != 1 ||
        EVP_PKEY_decapsulate(
            ctx.get(), secret->data(), &size, ciphertext.data(), ciphertext.size()) != 1 ||
        size != secret->size())
    {
        secureErase(secret->data(), secret->size());
        return std::nullopt;
    }
    return secret;
}

bool
mlkemKeyValid(MLKEMVariant variant, Slice encapsulationKey)
{
    return static_cast<bool>(importKey(variant, encapsulationKey));
}

std::optional<MLKEMEncapsulation>
mlkemEncapsulate(MLKEMVariant variant, Slice encapsulationKey)
{
    auto const key = importKey(variant, encapsulationKey);
    if (!key)
        return std::nullopt;

    PKeyCtx const ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, key.get(), nullptr));
    if (!ctx || EVP_PKEY_encapsulate_init(ctx.get(), nullptr) != 1)
        Throw<std::runtime_error>("ML-KEM encapsulation setup failed");

    MLKEMEncapsulation result{.ciphertext = Buffer(mlkemCiphertextSize(variant))};
    std::size_t ciphertextSize = result.ciphertext.size();
    std::size_t secretSize = result.sharedSecret.size();
    if (EVP_PKEY_encapsulate(
            ctx.get(),
            result.ciphertext.data(),
            &ciphertextSize,
            result.sharedSecret.data(),
            &secretSize) != 1 ||
        ciphertextSize != result.ciphertext.size() || secretSize != result.sharedSecret.size())
        Throw<std::runtime_error>("ML-KEM encapsulation failed");
    return result;
}

SymmetricKey
hkdfSha256(Slice salt, Slice ikm, std::string_view info)
{
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = (kdf != nullptr) ? EVP_KDF_CTX_new(kdf) : nullptr;
    EVP_KDF_free(kdf);
    if (ctx == nullptr)
        Throw<std::runtime_error>("HKDF setup failed");

    // OSSL_PARAM takes non-const pointers, so the inputs are copied; the key material is
    // erased after the derivation.
    std::string digest{"SHA256"};
    Buffer ikmCopy(ikm.data(), ikm.size());
    Buffer saltCopy(salt.data(), salt.size());
    std::string infoCopy{info};
    std::array<OSSL_PARAM, 5> params = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest.data(), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, ikmCopy.data(), ikmCopy.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, infoCopy.data(), infoCopy.size()),
        OSSL_PARAM_construct_end(),
        OSSL_PARAM_construct_end()};
    // OpenSSL refuses an empty salt; with none it uses RFC 5869's default of zero bytes.
    if (!saltCopy.empty())
    {
        params[3] = OSSL_PARAM_construct_octet_string(
            OSSL_KDF_PARAM_SALT, saltCopy.data(), saltCopy.size());
    }

    SymmetricKey out{};
    int const ok = EVP_KDF_derive(ctx, out.data(), out.size(), params.data());
    EVP_KDF_CTX_free(ctx);
    secureErase(ikmCopy.data(), ikmCopy.size());
    secureErase(saltCopy.data(), saltCopy.size());
    if (ok != 1)
    {
        secureErase(out.data(), out.size());
        Throw<std::runtime_error>("HKDF failed");
    }
    return out;
}

Buffer
aes256GcmSeal(SymmetricKey const& key, AesGcmNonce const& nonce, Slice plaintext)
{
    Buffer sealed(plaintext.size() + kAesGcmTagSize);
    CipherCtx const ctx(EVP_CIPHER_CTX_new());
    int outSize = 0;
    int finalSize = 0;
    if (!ctx ||
        EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.data(), nonce.data()) != 1 ||
        EVP_EncryptUpdate(
            ctx.get(),
            sealed.data(),
            &outSize,
            plaintext.data(),
            static_cast<int>(plaintext.size())) != 1 ||
        EVP_EncryptFinal_ex(ctx.get(), sealed.data() + outSize, &finalSize) != 1 ||
        static_cast<std::size_t>(outSize) + static_cast<std::size_t>(finalSize) !=
            plaintext.size() ||
        EVP_CIPHER_CTX_ctrl(
            ctx.get(), EVP_CTRL_GCM_GET_TAG, kAesGcmTagSize, sealed.data() + plaintext.size()) != 1)
        Throw<std::runtime_error>("AES-256-GCM seal failed");
    return sealed;
}

std::optional<Buffer>
aes256GcmOpen(SymmetricKey const& key, AesGcmNonce const& nonce, Slice sealed)
{
    if (sealed.size() < kAesGcmTagSize)
        return std::nullopt;

    auto const size = sealed.size() - kAesGcmTagSize;
    Buffer plaintext(size);
    CipherCtx const ctx(EVP_CIPHER_CTX_new());
    int outSize = 0;
    int finalSize = 0;
    // EVP_CIPHER_CTX_ctrl takes a non-const pointer, so the tag is copied.
    std::array<std::uint8_t, kAesGcmTagSize> tag{};
    std::memcpy(tag.data(), sealed.data() + size, kAesGcmTagSize);
    if (!ctx ||
        EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.data(), nonce.data()) != 1 ||
        EVP_DecryptUpdate(
            ctx.get(), plaintext.data(), &outSize, sealed.data(), static_cast<int>(size)) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kAesGcmTagSize, tag.data()) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), plaintext.data() + outSize, &finalSize) != 1)
        return std::nullopt;
    return plaintext;
}

}  // namespace xrpl
