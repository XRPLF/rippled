#include <xrpl/protocol/SecretKey.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/rngfill.h>
#include <xrpl/crypto/csprng.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/falcon.h>
#include <xrpl/protocol/detail/mldsa65.h>
#include <xrpl/protocol/detail/secp256k1.h>
#include <xrpl/protocol/detail/shrincs.h>
#include <xrpl/protocol/detail/sphincs.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>

#include <boost/utility/string_view.hpp>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>

#include <ed25519.h>
#include <secp256k1.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#pragma push_macro("L")
#pragma push_macro("K")
#pragma push_macro("N")
#pragma push_macro("S")
#pragma push_macro("U")
#pragma push_macro("D")
#undef L
#undef K
#undef N
#undef S
#undef U
#undef D

extern "C" {
#include <fips202.h>
#include <packing.h>
#include <params.h>
#include <polyvec.h>
#include <sign.h>
}

// Define the dilithium functions and sizes with respect to functions named here
#ifndef CRYPTO_PUBLICKEYBYTES
#define CRYPTO_PUBLICKEYBYTES pqcrystals_dilithium2_PUBLICKEYBYTES
#endif

#ifndef CRYPTO_SECRETKEYBYTES
#define CRYPTO_SECRETKEYBYTES pqcrystals_dilithium2_SECRETKEYBYTES
#endif

#ifndef CRYPTO_BYTES
#define CRYPTO_BYTES pqcrystals_dilithium2_BYTES
#endif

// Ties params.h's resolved size to the mode the archive was actually compiled
// with (cmake/deps/dilithium.cmake), so a future mode change that isn't
// propagated to this translation unit fails the build instead of corrupting
// SecretKey's fixed-size buffer at runtime.
static_assert(
    CRYPTO_PUBLICKEYBYTES == xrpl::PublicKey::kDilithiumSize,
    "Dilithium public key size mismatch");
static_assert(
    CRYPTO_SECRETKEYBYTES == xrpl::SecretKey::kDilithiumSize,
    "Dilithium secret key size mismatch");
static_assert(
    CRYPTO_BYTES == xrpl::PublicKey::kDilithiumSignatureSize,
    "Dilithium signature size mismatch");

#ifndef crypto_sign_keypair
#define crypto_sign_keypair pqcrystals_dilithium2_ref_keypair
#endif

#ifndef crypto_sign_signature
#define crypto_sign_signature pqcrystals_dilithium2_ref_signature
#endif

extern "C" void
randombytes(uint8_t* buf, size_t size)
{
    beast::rngfill(buf, size, xrpl::cryptoPrng());
}

// The PQClean header declares C functions without extern "C".
extern "C" {
#include <pqclean_falcon-padded-512_clean/api.h>
}

static_assert(
    PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_PUBLICKEYBYTES == XRPL_FALCON_PUBLIC_KEY_BYTES &&
        XRPL_FALCON_PUBLIC_KEY_BYTES == xrpl::PublicKey::kFalconSize,
    "Falcon public key size mismatch");
static_assert(
    PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_SECRETKEYBYTES == XRPL_FALCON_SECRET_KEY_BYTES &&
        XRPL_FALCON_SECRET_KEY_BYTES == xrpl::SecretKey::kFalconSize,
    "Falcon secret key size mismatch");
static_assert(
    PQCLEAN_FALCONPADDED512_CLEAN_CRYPTO_BYTES == XRPL_FALCON_SIGNATURE_BYTES &&
        XRPL_FALCON_SIGNATURE_BYTES == xrpl::PublicKey::kFalconSignatureSize,
    "Falcon signature size mismatch");

static_assert(
    XRPL_MLDSA65_PUBLIC_KEY_BYTES == xrpl::PublicKey::kMLDSA65Size,
    "ML-DSA-65 public key size mismatch");
static_assert(
    XRPL_MLDSA65_SECRET_KEY_BYTES == xrpl::SecretKey::kMLDSA65Size,
    "ML-DSA-65 secret key size mismatch");
static_assert(
    XRPL_MLDSA65_SIGNATURE_BYTES == xrpl::PublicKey::kMLDSA65SignatureSize,
    "ML-DSA-65 signature size mismatch");

// The random source of the Falcon code (cmake/deps/falcon_shims/randombytes.h): its key
// generation seed, signing nonce and sampler seed.
extern "C" void
xrpl_falcon_randombytes(std::uint8_t* output, std::size_t n)
{
    beast::rngfill(output, n, xrpl::cryptoPrng());
}

namespace xrpl {

void
SecretKey::SecureDelete::operator()(std::uint8_t* p) const noexcept
{
    secureErase(p, kDilithiumSize);
    delete[] p;
}

SecretKey::DilithiumBytes
SecretKey::makeDilithium(std::uint8_t const* bytes)
{
    DilithiumBytes result(new std::uint8_t[kDilithiumSize]);
    std::memcpy(result.get(), bytes, kDilithiumSize);
    return result;
}

void
SecretKey::FalconSecureDelete::operator()(std::uint8_t* p) const noexcept
{
    secureErase(p, kFalconSize);
    delete[] p;
}

SecretKey::FalconBytes
SecretKey::makeFalcon(std::uint8_t const* bytes)
{
    FalconBytes result(new std::uint8_t[kFalconSize]);
    std::memcpy(result.get(), bytes, kFalconSize);
    return result;
}

void
SecretKey::ShrincsSecureDelete::operator()(std::uint8_t* p) const noexcept
{
    secureErase(p, kShrincsSize);
    delete[] p;
}

SecretKey::ShrincsBytes
SecretKey::makeShrincs(std::uint8_t const* bytes)
{
    ShrincsBytes result(new std::uint8_t[kShrincsSize]);
    std::memcpy(result.get(), bytes, kShrincsSize);
    return result;
}

void
SecretKey::SphincsSecureDelete::operator()(std::uint8_t* p) const noexcept
{
    secureErase(p, kSphincsSize);
    delete[] p;
}

SecretKey::SphincsBytes
SecretKey::makeSphincs(std::uint8_t const* bytes)
{
    SphincsBytes result(new std::uint8_t[kSphincsSize]);
    std::memcpy(result.get(), bytes, kSphincsSize);
    return result;
}

void
SecretKey::MLDSA65SecureDelete::operator()(std::uint8_t* p) const noexcept
{
    secureErase(p, kMLDSA65Size);
    delete[] p;
}

SecretKey::MLDSA65Bytes
SecretKey::makeMLDSA65(std::uint8_t const* bytes)
{
    MLDSA65Bytes result(new std::uint8_t[kMLDSA65Size]);
    std::memcpy(result.get(), bytes, kMLDSA65Size);
    return result;
}

SecretKey::SecretKey(std::array<std::uint8_t, kSize> const& key)
{
    std::memcpy(buf_, key.data(), key.size());
}

SecretKey::SecretKey(std::array<std::uint8_t, kDilithiumSize> const& key)
    : dilithium_(makeDilithium(key.data()))
{
}

SecretKey::SecretKey(Slice const& slice)
{
    if (slice.size() == kSize)
    {
        std::memcpy(buf_, slice.data(), kSize);
    }
    else if (slice.size() == kDilithiumSize)
    {
        dilithium_ = makeDilithium(slice.data());
    }
    else if (slice.size() == kFalconSize)
    {
        falcon_ = makeFalcon(slice.data());
    }
    else if (slice.size() == kShrincsSize)
    {
        shrincs_ = makeShrincs(slice.data());
    }
    else if (slice.size() == kSphincsSize)
    {
        sphincs_ = makeSphincs(slice.data());
    }
    else if (slice.size() == kMLDSA65Size)
    {
        mldsa65_ = makeMLDSA65(slice.data());
    }
    else
    {
        logicError("SecretKey::SecretKey: invalid size");
    }
}

SecretKey::~SecretKey()
{
    secureErase(buf_, sizeof(buf_));
}

SecretKey::SecretKey(SecretKey const& other)
    : dilithium_(other.dilithium_ ? makeDilithium(other.dilithium_.get()) : nullptr)
{
    if (other.falcon_)
        falcon_ = makeFalcon(other.falcon_.get());
    if (other.shrincs_)
        shrincs_ = makeShrincs(other.shrincs_.get());
    if (other.sphincs_)
        sphincs_ = makeSphincs(other.sphincs_.get());
    if (other.mldsa65_)
        mldsa65_ = makeMLDSA65(other.mldsa65_.get());
    std::memcpy(buf_, other.buf_, kSize);
}

SecretKey&
SecretKey::operator=(SecretKey const& other)
{
    // The copy is made first, so a failed allocation leaves this key unchanged.
    SecretKey copy(other);
    swap(copy);
    return *this;
}

SecretKey::SecretKey(SecretKey&& other) noexcept : dilithium_(std::move(other.dilithium_))
{
    falcon_ = std::move(other.falcon_);
    shrincs_ = std::move(other.shrincs_);
    sphincs_ = std::move(other.sphincs_);
    mldsa65_ = std::move(other.mldsa65_);
    std::memcpy(buf_, other.buf_, kSize);
    secureErase(other.buf_, kSize);
}

SecretKey&
SecretKey::operator=(SecretKey&& other) noexcept
{
    if (this == &other)
        return *this;

    // The unique_ptr assignment frees the old Dilithium block through SecureDelete and leaves
    // other.dilithium_ null.
    dilithium_ = std::move(other.dilithium_);
    falcon_ = std::move(other.falcon_);
    shrincs_ = std::move(other.shrincs_);
    sphincs_ = std::move(other.sphincs_);
    mldsa65_ = std::move(other.mldsa65_);
    secureErase(buf_, kSize);
    std::memcpy(buf_, other.buf_, kSize);
    secureErase(other.buf_, kSize);
    return *this;
}

void
SecretKey::swap(SecretKey& other) noexcept
{
    dilithium_.swap(other.dilithium_);
    falcon_.swap(other.falcon_);
    shrincs_.swap(other.shrincs_);
    sphincs_.swap(other.sphincs_);
    mldsa65_.swap(other.mldsa65_);
    std::swap_ranges(std::begin(buf_), std::end(buf_), std::begin(other.buf_));
}

std::string
SecretKey::toString() const
{
    return strHex(*this);
}

namespace detail {

void
copyUInt32(std::uint8_t* out, std::uint32_t v)
{
    *out++ = v >> 24;
    *out++ = (v >> 16) & 0xff;
    *out++ = (v >> 8) & 0xff;
    *out = v & 0xff;
}

UInt256
deriveDeterministicRootKey(Seed const& seed)
{
    // We fill this buffer with the seed and append a 32-bit "counter"
    // that counts how many attempts we've had to make to generate a
    // non-zero key that's less than the curve's order:
    //
    //                       1    2
    //      0                6    0
    // buf  |----------------|----|
    //      |      seed      | seq|

    std::array<std::uint8_t, 20> buf{};
    std::ranges::copy(seed, buf.begin());

    // The odds that this loop executes more than once are negligible
    // but *just* in case someone managed to generate a key that required
    // more iterations loop a few times.
    for (std::uint32_t seq = 0; seq != 128; ++seq)
    {
        copyUInt32(buf.data() + 16, seq);

        auto const ret = sha512Half(buf);

        if (secp256k1_ec_seckey_verify(secp256k1Context(), ret.data()) == 1)
        {
            secureErase(buf.data(), buf.size());
            return ret;
        }
    }

    Throw<std::runtime_error>("Unable to derive generator from seed");
}

//------------------------------------------------------------------------------
/**
 * Produces a sequence of secp256k1 key pairs.
 *
 * The reference implementation of the XRP Ledger uses a custom derivation
 * algorithm which enables the derivation of an entire family of secp256k1
 * keypairs from a single 128-bit seed. The algorithm predates widely-used
 * standards like BIP-32 and BIP-44.
 *
 * Important note to implementers:
 *
 *     Using this algorithm is not required: all valid secp256k1 keypairs will
 *     work correctly. Third party implementations can use whatever mechanisms
 *     they prefer. However, implementers of wallets or other tools that allow
 *     users to use existing accounts should consider at least supporting this
 *     derivation technique to make it easier for users to 'import' accounts.
 *
 * For more details, please check out:
 *     https://xrpl.org/cryptographic-keys.html#secp256k1-key-derivation
 */
class Generator
{
private:
    UInt256 root_;
    std::array<std::uint8_t, 33> generator_{};

    [[nodiscard]] UInt256
    calculateTweak(std::uint32_t seq) const
    {
        // We fill the buffer with the generator, the provided sequence
        // and a 32-bit counter tracking the number of attempts we have
        // already made looking for a non-zero key that's less than the
        // curve's order:
        //                                        3    3    4
        //      0          pubGen                 3    7    1
        // buf  |---------------------------------|----|----|
        //      |            generator            | seq| cnt|

        std::array<std::uint8_t, 41> buf{};
        std::ranges::copy(generator_, buf.begin());
        copyUInt32(buf.data() + 33, seq);

        // The odds that this loop executes more than once are negligible
        // but we impose a maximum limit just in case.
        for (std::uint32_t subseq = 0; subseq != 128; ++subseq)
        {
            copyUInt32(buf.data() + 37, subseq);

            auto const ret = sha512HalfS(buf);

            if (secp256k1_ec_seckey_verify(secp256k1Context(), ret.data()) == 1)
            {
                secureErase(buf.data(), buf.size());
                return ret;
            }
        }

        Throw<std::runtime_error>("Unable to derive generator from seed");
    }

public:
    explicit Generator(Seed const& seed) : root_(deriveDeterministicRootKey(seed))
    {
        secp256k1_pubkey pubkey;
        if (secp256k1_ec_pubkey_create(secp256k1Context(), &pubkey, root_.data()) != 1)
            logicError("derivePublicKey: secp256k1_ec_pubkey_create failed");

        auto len = generator_.size();

        if (secp256k1_ec_pubkey_serialize(
                secp256k1Context(), generator_.data(), &len, &pubkey, SECP256K1_EC_COMPRESSED) != 1)
            logicError("derivePublicKey: secp256k1_ec_pubkey_serialize failed");
    }

    ~Generator()
    {
        secureErase(root_.data(), root_.size());
        secureErase(generator_.data(), generator_.size());
    }

    /**
     * Generate the nth key pair.
     */
    std::pair<PublicKey, SecretKey>
    operator()(std::size_t ordinal) const
    {
        // Generates Nth secret key:
        auto const gsk = [this, tweak = calculateTweak(ordinal)] {
            auto rpk = root_;

            if (secp256k1_ec_seckey_tweak_add(secp256k1Context(), rpk.data(), tweak.data()) == 1)
            {
                SecretKey const sk{Slice{rpk.data(), rpk.size()}};
                secureErase(rpk.data(), rpk.size());
                return sk;
            }

            logicError("Unable to add a tweak!");
        }();

        return {derivePublicKey(KeyType::Secp256k1, gsk), gsk};
    }
};

}  // namespace detail

namespace {

// An EC_KEY on P-256 holding the secret scalar `sk`.
std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)>
p256PrivateKey(SecretKey const& sk)
{
    std::unique_ptr<EC_KEY, decltype(&EC_KEY_free)> key{
        EC_KEY_new_by_curve_name(NID_X9_62_prime256v1), &EC_KEY_free};
    std::unique_ptr<BIGNUM, decltype(&BN_clear_free)> const scalar{
        BN_bin2bn(sk.data(), static_cast<int>(sk.size()), nullptr), &BN_clear_free};
    // LCOV_EXCL_START
    if (key == nullptr || scalar == nullptr || EC_KEY_set_private_key(key.get(), scalar.get()) != 1)
    {
        logicError("P-256: cannot load the secret key");
    }
    // LCOV_EXCL_STOP
    return key;
}

// Replaces s with n - s when s is above half the group order, the form verify refuses.
void
normalizeLowS(ECDSA_SIG& sig, EC_KEY const& key)
{
    BIGNUM const* r = nullptr;
    BIGNUM const* s = nullptr;
    ECDSA_SIG_get0(&sig, &r, &s);
    BIGNUM const* const order = EC_GROUP_get0_order(EC_KEY_get0_group(&key));
    std::unique_ptr<BIGNUM, decltype(&BN_free)> const half{BN_dup(order), &BN_free};
    // LCOV_EXCL_START
    if (half == nullptr || BN_rshift1(half.get(), half.get()) != 1)
    {
        logicError("sign: cannot compute half the P-256 order");
    }
    // LCOV_EXCL_STOP
    if (BN_cmp(s, half.get()) <= 0)
        return;

    // ECDSA_SIG_set0 takes ownership of both numbers only when it succeeds.
    BIGNUM* const lowS = BN_new();
    BIGNUM* const rCopy = BN_dup(r);
    // LCOV_EXCL_START
    if (lowS == nullptr || rCopy == nullptr || BN_sub(lowS, order, s) != 1 ||
        ECDSA_SIG_set0(&sig, rCopy, lowS) != 1)
    {
        BN_free(lowS);
        BN_free(rCopy);
        logicError("sign: cannot normalize a P-256 signature");
    }
    // LCOV_EXCL_STOP
}

// Signs `m` with a Falcon secret key: the padded form, PublicKey::kFalconSignatureSize bytes.
Buffer
signFalcon(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kFalconSize)
        Throw<std::invalid_argument>("sign: a Falcon key needs a 1281-byte secret key");

    Buffer sig(PublicKey::kFalconSignatureSize);
    std::size_t len = 0;
    if (PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_signature(
            sig.data(), &len, m.data(), m.size(), sk.data()) != 0)
        Throw<std::invalid_argument>("sign: the Falcon secret key does not decode");
    if (len != PublicKey::kFalconSignatureSize)
        logicError("sign: a padded Falcon signature is not 666 bytes");
    return sig;
}

// Signs `m` with an ML-DSA-65 secret key and an empty context.
Buffer
signMLDSA65(SecretKey const& sk, Slice const& m)
{
    if (sk.size() != SecretKey::kMLDSA65Size)
        Throw<std::invalid_argument>("sign: an ML-DSA-65 key needs a 4032-byte secret key");

    Buffer sig(PublicKey::kMLDSA65SignatureSize);
    if (xrpl_mldsa65_sign(sig.data(), m.data(), m.size(), sk.data()) != 0)
        logicError("sign: an ML-DSA-65 signature is not 3309 bytes");
    return sig;
}

}  // namespace

Buffer
signDigest(PublicKey const& pk, SecretKey const& sk, UInt256 const& digest)
{
    if (publicKeyType(pk.slice()) == KeyType::Falcon)
        return signFalcon(sk, Slice{digest.data(), digest.size()});

    if (publicKeyType(pk.slice()) == KeyType::Shrincs)
        return detail::shrincsSign(sk, Slice{digest.data(), digest.size()});

    if (publicKeyType(pk.slice()) == KeyType::Sphincs)
        return detail::sphincsSign(sk, Slice{digest.data(), digest.size()});

    if (publicKeyType(pk.slice()) == KeyType::MLDSA65)
        return signMLDSA65(sk, Slice{digest.data(), digest.size()});

    if (publicKeyType(pk.slice()) == KeyType::Dilithium)
    {
        if (sk.size() != SecretKey::kDilithiumSize)
        {
            Throw<std::invalid_argument>(
                "signDigest: a Dilithium key needs a 2560-byte secret key");
        }

        uint8_t sig[CRYPTO_BYTES];
        size_t len = 0;
        // Sign the digest data directly, with an empty context string
        if (crypto_sign_signature(
                sig,
                &len,
                reinterpret_cast<unsigned char const*>(digest.data()),
                digest.size(),
                nullptr,
                0,
                sk.data()) != 0)
            logicError("signDigest: crypto_sign_signature failed");
        return Buffer{sig, len};
    }

    if (pq::isValidatorReference(pk.slice()))
    {
        // A validator reference names a UovIp key, the only uov type; `sk`
        // holds its 32 byte seed.
        auto const sig = pq::sign(
            pq::KeyType::UovIp, Slice(sk.data(), sk.size()), Slice(digest.data(), digest.size()));
        if (!sig)
            logicError("signDigest: uov signing failed");
        return Buffer{sig->data(), sig->size()};
    }

    if (publicKeyType(pk.slice()) != KeyType::Secp256k1)
        logicError("sign: secp256k1 required for digest signing");

    BOOST_ASSERT(sk.size() == 32);
    secp256k1_ecdsa_signature sigImp;
    if (secp256k1_ecdsa_sign(
            secp256k1Context(),
            &sigImp,
            reinterpret_cast<unsigned char const*>(digest.data()),
            reinterpret_cast<unsigned char const*>(sk.data()),
            secp256k1_nonce_function_rfc6979,
            nullptr) != 1)
        logicError("sign: secp256k1_ecdsa_sign failed");

    unsigned char sig[72];
    size_t len = sizeof(sig);
    if (secp256k1_ecdsa_signature_serialize_der(secp256k1Context(), sig, &len, &sigImp) != 1)
        logicError("sign: secp256k1_ecdsa_signature_serialize_der failed");

    return Buffer{sig, len};
}

Buffer
sign(PublicKey const& pk, SecretKey const& sk, Slice const& m)
{
    auto const type = publicKeyType(pk.slice());
    if (!type)
        logicError("sign: invalid type");
    switch (*type)
    {
        case KeyType::Ed25519: {
            Buffer b(64);
            ed25519_sign(m.data(), m.size(), sk.data(), pk.data() + 1, b.data());
            return b;
        }
        case KeyType::Secp256k1: {
            Sha512HalfHasher h;
            h(m.data(), m.size());
            auto const digest = Sha512HalfHasher::result_type(h);

            secp256k1_ecdsa_signature sigImp;
            if (secp256k1_ecdsa_sign(
                    secp256k1Context(),
                    &sigImp,
                    reinterpret_cast<unsigned char const*>(digest.data()),
                    reinterpret_cast<unsigned char const*>(sk.data()),
                    secp256k1_nonce_function_rfc6979,
                    nullptr) != 1)
                logicError("sign: secp256k1_ecdsa_sign failed");

            unsigned char sig[72];
            size_t len = sizeof(sig);
            if (secp256k1_ecdsa_signature_serialize_der(secp256k1Context(), sig, &len, &sigImp) !=
                1)
                logicError("sign: secp256k1_ecdsa_signature_serialize_der failed");

            return Buffer{sig, len};
        }
        case KeyType::P256: {
            auto const digest = sha256(m);
            auto const key = p256PrivateKey(sk);
            std::unique_ptr<ECDSA_SIG, decltype(&ECDSA_SIG_free)> const sig{
                ECDSA_do_sign(digest.data(), static_cast<int>(digest.size()), key.get()),
                &ECDSA_SIG_free};

            // A P-256 DER signature is at most 72 bytes.
            std::array<unsigned char, 72> der{};
            unsigned char* out = der.data();
            // LCOV_EXCL_START
            if (sig == nullptr)
            {
                logicError("sign: cannot produce a P-256 signature");
            }
            // LCOV_EXCL_STOP
            normalizeLowS(*sig, *key);
            int const len = i2d_ECDSA_SIG(sig.get(), nullptr);
            // LCOV_EXCL_START
            if (len <= 0 || len > static_cast<int>(der.size()) ||
                i2d_ECDSA_SIG(sig.get(), &out) != len)
            {
                logicError("sign: cannot produce a P-256 signature");
            }
            // LCOV_EXCL_STOP
            return Buffer{der.data(), static_cast<std::size_t>(len)};
        }
        case KeyType::Dilithium: {
            if (sk.size() != SecretKey::kDilithiumSize)
                Throw<std::invalid_argument>("sign: a Dilithium key needs a 2560-byte secret key");

            uint8_t sig[CRYPTO_BYTES];
            size_t len = 0;
            if (crypto_sign_signature(sig, &len, m.data(), m.size(), nullptr, 0, sk.data()) != 0)
                logicError("sign: crypto_sign_signature failed");
            return Buffer{sig, len};
        }
        case KeyType::UOV: {
            // A uov reference names a UovIp key, the only uov type; `sk`
            // holds its 32 byte seed.
            auto const sig = pq::sign(pq::KeyType::UovIp, Slice(sk.data(), sk.size()), m);
            if (!sig)
                logicError("sign: uov signing failed");
            return Buffer{sig->data(), sig->size()};
        }
        case KeyType::Falcon:
            return signFalcon(sk, m);
        // A SHRINCS key signs a message as its SHA512-Half, as a secp256k1 key does.
        case KeyType::Shrincs: {
            auto const digest = sha512Half(m);
            return detail::shrincsSign(sk, Slice{digest.data(), digest.size()});
        }
        case KeyType::Sphincs:
            return detail::sphincsSign(sk, m);
        case KeyType::MLDSA65:
            return signMLDSA65(sk, m);
        default:
            logicError("sign: invalid type");
    }
}

SecretKey
randomSecretKey()
{
    std::uint8_t buf[32];
    beast::rngfill(buf, sizeof(buf), cryptoPrng());
    SecretKey const sk(Slice{buf, sizeof(buf)});
    secureErase(buf, sizeof(buf));
    return sk;
}

SecretKey
randomSecretKey(KeyType type)
{
    if (type == KeyType::Shrincs)
    {
        std::array<std::uint8_t, detail::kShrincsSeedSize> seed{};
        beast::rngfill(seed.data(), seed.size(), cryptoPrng());
        auto sk = detail::shrincsSecretKey(
            Slice{seed.data(), seed.size()}, detail::kShrincsAccountStructure);
        secureErase(seed.data(), seed.size());
        return sk;
    }

    if (type == KeyType::Sphincs)
    {
        std::array<std::uint8_t, detail::kSphincsSeedSize> seed{};
        beast::rngfill(seed.data(), seed.size(), cryptoPrng());
        auto sk = detail::sphincsSecretKey(seed);
        secureErase(seed.data(), seed.size());
        return sk;
    }

    if (type == KeyType::Falcon)
    {
        std::uint8_t pk[PublicKey::kFalconSize];
        std::uint8_t buf[SecretKey::kFalconSize];
        if (PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_keypair(pk, buf) != 0)
            logicError("randomSecretKey: Falcon key generation failed");
        SecretKey const sk(Slice{buf, sizeof(buf)});
        secureErase(buf, sizeof(buf));
        return sk;
    }

    if (type == KeyType::MLDSA65)
    {
        std::array<std::uint8_t, XRPL_MLDSA65_SEED_BYTES> xi{};
        beast::rngfill(xi.data(), xi.size(), cryptoPrng());
        std::uint8_t pk[PublicKey::kMLDSA65Size];
        std::uint8_t buf[SecretKey::kMLDSA65Size];
        xrpl_mldsa65_keypair_from_seed(pk, buf, xi.data());
        SecretKey const sk(Slice{buf, sizeof(buf)});
        secureErase(buf, sizeof(buf));
        secureErase(xi.data(), xi.size());
        return sk;
    }

    if (type != KeyType::Dilithium)
        return randomSecretKey();

    uint8_t pk[CRYPTO_PUBLICKEYBYTES];
    uint8_t buf[CRYPTO_SECRETKEYBYTES];
    crypto_sign_keypair(pk, buf);
    SecretKey const sk(Slice{buf, CRYPTO_SECRETKEYBYTES});
    secureErase(buf, sizeof(buf));
    return sk;
}

namespace detail {

// FIPS 204 ML-DSA.KeyGen_internal(xi): the steps of the library's crypto_sign_keypair with xi
// supplied instead of drawn from randombytes.
void
dilithiumKeypairFromSeed(uint8_t* pk, uint8_t* sk, uint8_t const* xi)
{
    uint8_t seedbuf[(2 * SEEDBYTES) + CRHBYTES];
    uint8_t tr[TRBYTES];
    polyvecl mat[K], s1, s1hat;
    polyveck t1, t0, s2;

    std::memcpy(seedbuf, xi, SEEDBYTES);
    seedbuf[SEEDBYTES + 0] = K;
    seedbuf[SEEDBYTES + 1] = L;
    shake256(seedbuf, (2 * SEEDBYTES) + CRHBYTES, seedbuf, SEEDBYTES + 2);
    uint8_t const* rho = seedbuf;
    uint8_t const* rhoprime = rho + SEEDBYTES;
    uint8_t const* key = rhoprime + CRHBYTES;

    polyvec_matrix_expand(mat, rho);
    polyvecl_uniform_eta(&s1, rhoprime, 0);
    polyveck_uniform_eta(&s2, rhoprime, L);

    s1hat = s1;
    polyvecl_ntt(&s1hat);
    polyvec_matrix_pointwise_montgomery(&t1, mat, &s1hat);
    polyveck_reduce(&t1);
    polyveck_invntt_tomont(&t1);
    polyveck_add(&t1, &t1, &s2);

    polyveck_caddq(&t1);
    polyveck_power2round(&t1, &t0, &t1);
    pack_pk(pk, rho, &t1);

    shake256(tr, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
    pack_sk(sk, rho, tr, key, &t0, &s1, &s2);

    secureErase(seedbuf, sizeof(seedbuf));
    secureErase(&s1, sizeof(s1));
    secureErase(&s1hat, sizeof(s1hat));
    secureErase(&s2, sizeof(s2));
    secureErase(&t0, sizeof(t0));
    secureErase(&t1, sizeof(t1));
}

// Recomputes the public key of a packed ML-DSA-44 secret key, t1 = Power2Round(A s1 + s2), and
// returns whether the secret's tr is H(pk, 64), as FIPS 204 Algorithm 6 line 9 makes it.
bool
dilithiumPublicKeyFromSecret(uint8_t* pk, uint8_t const* sk)
{
    uint8_t seedbuf[(2 * SEEDBYTES) + TRBYTES];
    uint8_t* rho = seedbuf;
    uint8_t* tr = rho + SEEDBYTES;
    uint8_t* key = tr + TRBYTES;
    polyvecl mat[K], s1, s1hat;
    polyveck t0, t1, s2;

    unpack_sk(rho, tr, key, &t0, &s1, &s2, sk);

    polyvec_matrix_expand(mat, rho);
    s1hat = s1;
    polyvecl_ntt(&s1hat);
    polyvec_matrix_pointwise_montgomery(&t1, mat, &s1hat);
    polyveck_reduce(&t1);
    polyveck_invntt_tomont(&t1);
    polyveck_add(&t1, &t1, &s2);

    polyveck_caddq(&t1);
    polyveck_power2round(&t1, &t0, &t1);
    pack_pk(pk, rho, &t1);

    uint8_t trOfPk[TRBYTES];
    shake256(trOfPk, TRBYTES, pk, CRYPTO_PUBLICKEYBYTES);
    bool const trMatches = std::equal(trOfPk, trOfPk + TRBYTES, tr);

    secureErase(seedbuf, sizeof(seedbuf));
    secureErase(&s1, sizeof(s1));
    secureErase(&s1hat, sizeof(s1hat));
    secureErase(&s2, sizeof(s2));
    secureErase(&t0, sizeof(t0));
    return trMatches;
}

}  // namespace detail

namespace {

// Domain of a seeded Falcon key: absorbed by SHAKE256 before the seed bytes.
constexpr std::string_view kFalconSeedDomain = "XRPL Falcon-512 key";

// Role tags of a seeded SHRINCS key: hashed by SHA-512 before the seed bytes.
constexpr std::string_view kShrincsAccountTag = "XRPL SHRINCS account";
constexpr std::string_view kShrincsValidatorTag = "XRPL SHRINCS validator signing";

// Domain of a seeded SLH-DSA key: absorbed by SHAKE256 before the seed bytes.
constexpr std::string_view kSphincsSeedDomain = "XRPL SLH-DSA-SHA2-128s key";

// Size in bytes of a Seed.
constexpr std::size_t kSeedBytes = 16;

}  // namespace

SecretKey
generateSecretKey(KeyType type, Seed const& seed)
{
    if (type == KeyType::Ed25519)
    {
        auto key = sha512HalfS(Slice(seed.data(), seed.size()));
        SecretKey const sk{Slice{key.data(), key.size()}};
        secureErase(key.data(), key.size());
        return sk;
    }

    if (type == KeyType::Secp256k1)
    {
        auto key = detail::deriveDeterministicRootKey(seed);
        SecretKey const sk{Slice{key.data(), key.size()}};
        secureErase(key.data(), key.size());
        return sk;
    }

    if (type == KeyType::P256)
    {
        auto key = detail::deriveDeterministicRootKey(seed);
        SecretKey const sk{Slice{key.data(), key.size()}};
        secureErase(key.data(), key.size());
        return sk;
    }

    if (type == KeyType::Dilithium)
    {
        uint8_t pk[CRYPTO_PUBLICKEYBYTES];
        uint8_t buf[CRYPTO_SECRETKEYBYTES];
        auto key = sha512HalfS(Slice(seed.data(), seed.size()));
        detail::dilithiumKeypairFromSeed(pk, buf, key.data());
        SecretKey const sk{Slice{buf, CRYPTO_SECRETKEYBYTES}};
        secureErase(buf, CRYPTO_SECRETKEYBYTES);
        secureErase(key.data(), key.size());
        return sk;
    }

    if (type == KeyType::MLDSA65)
    {
        std::uint8_t pk[PublicKey::kMLDSA65Size];
        std::uint8_t buf[SecretKey::kMLDSA65Size];
        auto key = sha512HalfS(Slice(seed.data(), seed.size()));
        static_assert(decltype(key)::kBytes == XRPL_MLDSA65_SEED_BYTES);
        xrpl_mldsa65_keypair_from_seed(pk, buf, key.data());
        SecretKey const sk{Slice{buf, sizeof(buf)}};
        secureErase(buf, sizeof(buf));
        secureErase(key.data(), key.size());
        return sk;
    }

    if (type == KeyType::Falcon)
    {
        std::array<std::uint8_t, kFalconSeedDomain.size() + kSeedBytes> input{};
        std::memcpy(input.data(), kFalconSeedDomain.data(), kFalconSeedDomain.size());
        std::memcpy(input.data() + kFalconSeedDomain.size(), seed.data(), kSeedBytes);

        std::uint8_t pk[PublicKey::kFalconSize];
        std::uint8_t buf[SecretKey::kFalconSize];
        int const result = xrpl_falcon_keypair_from_seed(pk, buf, input.data(), input.size());
        secureErase(input.data(), input.size());
        if (result != 0)
        {
            secureErase(buf, sizeof(buf));
            logicError("generateSecretKey: Falcon key generation failed");
        }
        SecretKey const sk{Slice{buf, sizeof(buf)}};
        secureErase(buf, sizeof(buf));
        return sk;
    }

    if (type == KeyType::Shrincs)
        return detail::shrincsSecretKey(kShrincsAccountTag, seed, detail::kShrincsAccountStructure);

    if (type == KeyType::Sphincs)
    {
        std::array<std::uint8_t, kSphincsSeedDomain.size() + kSeedBytes> input{};
        std::memcpy(input.data(), kSphincsSeedDomain.data(), kSphincsSeedDomain.size());
        std::memcpy(input.data() + kSphincsSeedDomain.size(), seed.data(), kSeedBytes);

        std::array<std::uint8_t, detail::kSphincsSeedSize> keySeed{};
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> const ctx(
            EVP_MD_CTX_new(), &EVP_MD_CTX_free);
        bool const hashed = ctx && EVP_DigestInit_ex(ctx.get(), EVP_shake256(), nullptr) == 1 &&
            EVP_DigestUpdate(ctx.get(), input.data(), input.size()) == 1 &&
            EVP_DigestFinalXOF(ctx.get(), keySeed.data(), keySeed.size()) == 1;
        secureErase(input.data(), input.size());
        if (!hashed)
            logicError("generateSecretKey: SHAKE256 failed");

        auto sk = detail::sphincsSecretKey(keySeed);
        secureErase(keySeed.data(), keySeed.size());
        return sk;
    }

    logicError("generateSecretKey: unknown key type");
}

SecretKey
generateValidatorSecretKey(KeyType type, Seed const& seed)
{
    if (type == KeyType::Shrincs)
    {
        return detail::shrincsSecretKey(
            kShrincsValidatorTag, seed, detail::kShrincsValidatorStructure);
    }

    return generateSecretKey(type, seed);
}

std::optional<SecretKey>
shrincsValidatorSecretKey(Slice const& shrincsSeed)
{
    if (shrincsSeed.size() != detail::kShrincsSeedSize)
        return std::nullopt;

    return detail::shrincsSecretKey(shrincsSeed, detail::kShrincsValidatorStructure);
}

PublicKey
derivePublicKey(KeyType type, SecretKey const& sk)
{
    switch (type)
    {
        case KeyType::Secp256k1: {
            secp256k1_pubkey pubkeyImp;
            if (secp256k1_ec_pubkey_create(
                    secp256k1Context(),
                    &pubkeyImp,
                    reinterpret_cast<unsigned char const*>(sk.data())) != 1)
                logicError("derivePublicKey: secp256k1_ec_pubkey_create failed");

            unsigned char pubkey[33];
            std::size_t len = sizeof(pubkey);
            if (secp256k1_ec_pubkey_serialize(
                    secp256k1Context(), pubkey, &len, &pubkeyImp, SECP256K1_EC_COMPRESSED) != 1)
                logicError("derivePublicKey: secp256k1_ec_pubkey_serialize failed");

            return PublicKey{Slice{pubkey, len}};
        }
        case KeyType::Ed25519: {
            unsigned char buf[33];
            buf[0] = 0xED;
            ed25519_publickey(sk.data(), &buf[1]);
            return PublicKey(Slice{buf, sizeof(buf)});
        }
        case KeyType::P256: {
            auto const key = p256PrivateKey(sk);
            EC_GROUP const* const group = EC_KEY_get0_group(key.get());
            std::unique_ptr<EC_POINT, decltype(&EC_POINT_free)> const point{
                EC_POINT_new(group), &EC_POINT_free};
            std::unique_ptr<BIGNUM, decltype(&BN_free)> const x{BN_new(), &BN_free};
            std::unique_ptr<BIGNUM, decltype(&BN_free)> const y{BN_new(), &BN_free};

            // The key is the 0xF6 prefix followed by the 32-byte x and y coordinates.
            std::array<unsigned char, 65> buf{};
            buf[0] = 0xF6;
            // LCOV_EXCL_START
            if (point == nullptr || x == nullptr || y == nullptr ||
                EC_POINT_mul(
                    group,
                    point.get(),
                    EC_KEY_get0_private_key(key.get()),
                    nullptr,
                    nullptr,
                    nullptr) != 1 ||
                EC_POINT_get_affine_coordinates(group, point.get(), x.get(), y.get(), nullptr) !=
                    1 ||
                BN_bn2binpad(x.get(), &buf[1], 32) != 32 ||
                BN_bn2binpad(y.get(), &buf[33], 32) != 32)
            {
                logicError("derivePublicKey: cannot compute the P-256 public key");
            }
            // LCOV_EXCL_STOP
            return PublicKey{Slice{buf.data(), buf.size()}};
        }
        case KeyType::Dilithium: {
            if (sk.size() != SecretKey::kDilithiumSize)
            {
                Throw<std::invalid_argument>(
                    "derivePublicKey: a Dilithium key needs a 2560-byte secret key");
            }

            uint8_t pkData[CRYPTO_PUBLICKEYBYTES];
            if (!detail::dilithiumPublicKeyFromSecret(pkData, sk.data()))
            {
                Throw<std::invalid_argument>(
                    "derivePublicKey: Dilithium secret key does not match its public key");
            }

            return PublicKey{Slice{pkData, CRYPTO_PUBLICKEYBYTES}};
        }
        case KeyType::Falcon: {
            if (sk.size() != SecretKey::kFalconSize)
            {
                Throw<std::invalid_argument>(
                    "derivePublicKey: a Falcon key needs a 1281-byte secret key");
            }

            std::uint8_t pk[PublicKey::kFalconSize];
            if (xrpl_falcon_public_from_secret(pk, sk.data()) != 0)
            {
                Throw<std::invalid_argument>("derivePublicKey: not a Falcon-512 secret key");
            }
            return PublicKey{Slice{pk, sizeof(pk)}};
        }
        case KeyType::Shrincs:
            return detail::shrincsPublicKey(sk);
        case KeyType::Sphincs:
            return detail::sphincsPublicKey(sk);
        case KeyType::MLDSA65: {
            if (sk.size() != SecretKey::kMLDSA65Size)
            {
                Throw<std::invalid_argument>(
                    "derivePublicKey: an ML-DSA-65 key needs a 4032-byte secret key");
            }

            std::uint8_t pk[PublicKey::kMLDSA65Size];
            if (xrpl_mldsa65_public_from_secret(pk, sk.data()) != 0)
            {
                Throw<std::invalid_argument>(
                    "derivePublicKey: ML-DSA-65 secret key does not match its public key");
            }
            return PublicKey{Slice{pk, sizeof(pk)}};
        }
        default:
            logicError("derivePublicKey: bad key type");
    };
}

std::optional<PublicKey>
tryDerivePublicKey(KeyType type, SecretKey const& sk)
{
    // derivePublicKey calls logicError, which aborts, for a secp256k1 secret that is not a valid
    // scalar (zero, or not below the group order), so refuse that secret first.
    // A Falcon secret is refused for any other key type, which would read only its first bytes.
    if (type != KeyType::Falcon && sk.size() == SecretKey::kFalconSize)
        return std::nullopt;
    // So is a SHRINCS secret.
    if (type != KeyType::Shrincs && sk.size() == SecretKey::kShrincsSize)
        return std::nullopt;
    // So is a SLH-DSA secret.
    if (type != KeyType::Sphincs && sk.size() == SecretKey::kSphincsSize)
        return std::nullopt;
    // So is an ML-DSA-65 secret.
    if (type != KeyType::MLDSA65 && sk.size() == SecretKey::kMLDSA65Size)
        return std::nullopt;
    if (type == KeyType::Secp256k1 &&
        secp256k1_ec_seckey_verify(
            secp256k1Context(), reinterpret_cast<unsigned char const*>(sk.data())) != 1)
        return std::nullopt;

    try
    {
        return derivePublicKey(type, sk);
    }
    catch (std::invalid_argument const&)
    {
        return std::nullopt;
    }
}

std::pair<PublicKey, SecretKey>
generateKeyPair(KeyType type, Seed const& seed)
{
    switch (type)
    {
        case KeyType::Secp256k1: {
            detail::Generator const g(seed);
            return g(0);
        }
        case KeyType::P256: {
            auto const sk = generateSecretKey(type, seed);
            return {derivePublicKey(type, sk), sk};
        }
        case KeyType::UOV: {
            auto key = pq::seedFromFamilySeed(seed);
            SecretKey const sk{Slice{key.data(), key.size()}};
            secureErase(key.data(), key.size());
            auto const form =
                pq::publicKeyFromSeed(pq::KeyType::UovIp, Slice{sk.data(), sk.size()});
            if (!form)
                logicError("generateKeyPair: uov key derivation failed");
            return {
                PublicKey{makeSlice(pq::makeReference(pq::calcAccountID(makeSlice(*form))))}, sk};
        }
        default:
        case KeyType::Ed25519: {
            auto const sk = generateSecretKey(type, seed);
            return {derivePublicKey(type, sk), sk};
        }
    }
}

std::pair<PublicKey, SecretKey>
randomKeyPair(KeyType type)
{
    auto const sk = randomSecretKey(type);
    return {derivePublicKey(type, sk), sk};
}

template <>
std::optional<SecretKey>
parseBase58(TokenType type, std::string const& s)
{
    auto result = decodeBase58Token(s, type);
    if (result.empty())
        return std::nullopt;
    if (result.size() == SecretKey::kFalconSize)
    {
        SecretKey sk(makeSlice(result));
        secureErase(result.data(), result.size());
        return sk;
    }
    if (result.size() == SecretKey::kShrincsSize)
    {
        SecretKey sk(makeSlice(result));
        secureErase(result.data(), result.size());
        return sk;
    }
    if (result.size() == SecretKey::kSphincsSize)
    {
        SecretKey sk(makeSlice(result));
        secureErase(result.data(), result.size());
        return sk;
    }
    if (result.size() != SecretKey::kSize && result.size() != SecretKey::kDilithiumSize)
        return std::nullopt;
    SecretKey sk(makeSlice(result));
    secureErase(result.data(), result.size());
    return sk;
}

}  // namespace xrpl

#pragma pop_macro("K")
#pragma pop_macro("L")
#pragma pop_macro("N")
#pragma pop_macro("S")
#pragma pop_macro("U")
#pragma pop_macro("D")
