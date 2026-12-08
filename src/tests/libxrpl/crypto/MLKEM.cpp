#include <xrpl/crypto/MLKEM.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/strHex.h>

#include <gtest/gtest.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace xrpl;

namespace {

void
expectRoundTrip(MLKEMVariant variant, std::size_t keySize, std::size_t ciphertextSize)
{
    auto const pair = MLKEMKeyPair::generate(variant);
    auto const key = pair.encapsulationKey();
    EXPECT_EQ(key.size(), keySize);

    auto const sent = mlkemEncapsulate(variant, key);
    if (!sent)
    {
        FAIL() << "encapsulation refused a valid key";
    }
    EXPECT_EQ(sent->ciphertext.size(), ciphertextSize);

    auto const received = pair.decapsulate(sent->ciphertext);
    if (!received)
    {
        FAIL() << "decapsulation refused a ciphertext of the right size";
    }
    EXPECT_EQ(strHex(*received), strHex(sent->sharedSecret));
}

}  // namespace

TEST(MLKEM, round_trip_768)
{
    expectRoundTrip(MLKEMVariant::MLKEM768, 1184, 1088);
}

TEST(MLKEM, round_trip_1024)
{
    expectRoundTrip(MLKEMVariant::MLKEM1024, 1568, 1568);
}

TEST(MLKEM, changed_ciphertext_gives_another_secret)
{
    auto const pair = MLKEMKeyPair::generate(MLKEMVariant::MLKEM768);
    auto sent = mlkemEncapsulate(MLKEMVariant::MLKEM768, pair.encapsulationKey());
    if (!sent)
    {
        FAIL() << "encapsulation refused a valid key";
    }
    sent->ciphertext.data()[100] ^= 0x01;

    auto const received = pair.decapsulate(sent->ciphertext);
    if (!received)
    {
        FAIL() << "decapsulation refused a ciphertext of the right size";
    }
    EXPECT_NE(strHex(*received), strHex(sent->sharedSecret));
}

TEST(MLKEM, wrong_sizes_refused)
{
    auto const pair = MLKEMKeyPair::generate(MLKEMVariant::MLKEM1024);
    auto const key = pair.encapsulationKey();

    EXPECT_FALSE(mlkemEncapsulate(MLKEMVariant::MLKEM1024, Slice(key.data(), 1567)));
    EXPECT_FALSE(mlkemEncapsulate(MLKEMVariant::MLKEM768, key));
    EXPECT_FALSE(mlkemKeyValid(MLKEMVariant::MLKEM1024, Slice(key.data(), 1567)));

    Buffer const longCiphertext(1569);
    EXPECT_FALSE(pair.decapsulate(longCiphertext));
    Buffer const shortCiphertext(1088);
    EXPECT_FALSE(pair.decapsulate(shortCiphertext));

    std::array<std::uint8_t, 63> const seed{};
    EXPECT_THROW(
        (void)MLKEMKeyPair::fromSeed(MLKEMVariant::MLKEM1024, Slice(seed.data(), seed.size())),
        std::invalid_argument);
}

TEST(MLKEM, key_failing_import_check_refused)
{
    // Every 12-bit coefficient is 4095, above the modulus 3329.
    Buffer key(1568);
    std::fill(key.data(), key.data() + key.size(), 0xFF);

    EXPECT_FALSE(mlkemKeyValid(MLKEMVariant::MLKEM1024, key));
    EXPECT_FALSE(mlkemEncapsulate(MLKEMVariant::MLKEM1024, key));

    auto const pair = MLKEMKeyPair::generate(MLKEMVariant::MLKEM1024);
    EXPECT_TRUE(mlkemKeyValid(MLKEMVariant::MLKEM1024, pair.encapsulationKey()));
}

TEST(MLKEM, noble_cross_vector_1024)
{
    // @noble/post-quantum 0.7.1: ml_kem1024.keygen(seed) with seed bytes 0, 1, ..., 63, then
    // sha256 of publicKey.
    std::array<std::uint8_t, 64> seed{};
    for (std::size_t i = 0; i < seed.size(); ++i)
        seed[i] = static_cast<std::uint8_t>(i);

    auto const pair =
        MLKEMKeyPair::fromSeed(MLKEMVariant::MLKEM1024, Slice(seed.data(), seed.size()));
    auto const key = pair.encapsulationKey();
    ASSERT_EQ(key.size(), 1568);

    std::array<std::uint8_t, SHA256_DIGEST_LENGTH> digest{};
    SHA256(key.data(), key.size(), digest.data());
    EXPECT_EQ(strHex(digest), "C7B8FA0AA471D5AE18922D6CCAD5B31E1D84F92AE723ABFD13747018740A8530");
}

TEST(MLKEM, hkdf_rfc5869_case_1)
{
    std::array<std::uint8_t, 22> ikm{};
    ikm.fill(0x0b);
    std::array<std::uint8_t, 13> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i)
        salt[i] = static_cast<std::uint8_t>(i);
    std::string info;
    for (int i = 0xf0; i <= 0xf9; ++i)
        info.push_back(static_cast<char>(i));

    auto const okm =
        hkdfSha256(Slice(salt.data(), salt.size()), Slice(ikm.data(), ikm.size()), info);
    // The first 32 of the 42 bytes of OKM in RFC 5869 A.1.
    EXPECT_EQ(strHex(okm), "3CB25F25FAACD57A90434F64D0362F2A2D2D0A90CF1A5A4C5DB02D56ECC4C5BF");
}

TEST(MLKEM, hkdf_rfc5869_case_3_empty_salt)
{
    std::array<std::uint8_t, 22> ikm{};
    ikm.fill(0x0b);

    auto const okm = hkdfSha256(Slice{}, Slice(ikm.data(), ikm.size()), "");
    // The first 32 of the 42 bytes of OKM in RFC 5869 A.3.
    EXPECT_EQ(strHex(okm), "8DA4E775A563C18F715F802A063C5A31B8A11F5C5EE1879EC3454E5F3C738D2D");
}

TEST(MLKEM, aes_gcm_seal_open)
{
    SymmetricKey key{};
    key.fill(0x42);
    AesGcmNonce nonce{};
    nonce[11] = 7;
    std::string_view const text = "ledger 1234 closed";

    auto const sealed = aes256GcmSeal(key, nonce, Slice(text.data(), text.size()));
    EXPECT_EQ(sealed.size(), text.size() + 16);

    auto const opened = aes256GcmOpen(key, nonce, sealed);
    if (!opened)
    {
        FAIL() << "the sealed text did not open";
    }
    EXPECT_EQ(
        std::string_view(reinterpret_cast<char const*>(opened->data()), opened->size()), text);

    for (std::size_t const at : {std::size_t{0}, text.size(), sealed.size() - 1})
    {
        Buffer changed(sealed.data(), sealed.size());
        changed.data()[at] ^= 0x01;
        EXPECT_FALSE(aes256GcmOpen(key, nonce, changed)) << "changed byte " << at;
    }

    AesGcmNonce otherNonce = nonce;
    otherNonce[11] = 8;
    EXPECT_FALSE(aes256GcmOpen(key, otherNonce, sealed));
    EXPECT_FALSE(aes256GcmOpen(key, nonce, Slice(sealed.data(), 15)));
}
