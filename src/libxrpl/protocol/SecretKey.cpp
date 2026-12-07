#include <xrpl/protocol/SecretKey.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/utility/rngfill.h>
#include <xrpl/crypto/csprng.h>
#include <xrpl/crypto/secure_erase.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/falcon.h>
#include <xrpl/protocol/detail/secp256k1.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>

#include <boost/utility/string_view.hpp>

#include <openssl/evp.h>
#include <slh_dsa_c/slh_dsa.h>

#include <secp256k1.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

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
    secureErase(p, size);
    delete[] p;
}

SecretKey::HeapBytes
SecretKey::makeHeap(Slice const& slice)
{
    HeapBytes result(new std::uint8_t[slice.size()], SecureDelete{.size = slice.size()});
    std::memcpy(result.get(), slice.data(), slice.size());
    return result;
}

SecretKey::SecretKey(std::array<std::uint8_t, kSize> const& key)
{
    std::memcpy(buf_, key.data(), key.size());
}

SecretKey::SecretKey(Slice const& slice)
{
    if (!isSecretKeySize(slice.size()))
        logicError("SecretKey::SecretKey: invalid size");

    if (slice.size() == kSize)
    {
        std::memcpy(buf_, slice.data(), kSize);
    }
    else
    {
        heap_ = makeHeap(slice);
    }
}

SecretKey::~SecretKey()
{
    secureErase(buf_, sizeof(buf_));
}

SecretKey::SecretKey(SecretKey const& other)
    : heap_(other.heap_ ? makeHeap(Slice{other.data(), other.size()}) : HeapBytes{})
{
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

SecretKey::SecretKey(SecretKey&& other) noexcept : heap_(std::move(other.heap_))
{
    std::memcpy(buf_, other.buf_, kSize);
    secureErase(other.buf_, kSize);
}

SecretKey&
SecretKey::operator=(SecretKey&& other) noexcept
{
    if (this == &other)
        return *this;

    // The unique_ptr assignment frees the old heap block through SecureDelete, takes the size in
    // other's deleter and leaves other.heap_ null.
    heap_ = std::move(other.heap_);
    secureErase(buf_, kSize);
    std::memcpy(buf_, other.buf_, kSize);
    secureErase(other.buf_, kSize);
    return *this;
}

void
SecretKey::swap(SecretKey& other) noexcept
{
    heap_.swap(other.heap_);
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

Buffer
signDigest(PublicKey const& pk, SecretKey const& sk, UInt256 const& digest)
{
    auto const* const algorithm = keyAlgorithmOf(pk);
    if (algorithm == nullptr || algorithm->operations->signDigest == nullptr)
        logicError("sign: secp256k1 required for digest signing");

    return algorithm->operations->signDigest(sk, digest);
}

Buffer
sign(PublicKey const& pk, SecretKey const& sk, Slice const& m)
{
    auto const* const algorithm = keyAlgorithmOf(pk);
    if (algorithm == nullptr || algorithm->operations->signMessage == nullptr)
        logicError("sign: invalid type");

    return algorithm->operations->signMessage(pk, sk, m);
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

namespace {

// Size of the seed of a SLH-DSA-SHA2-128s key: SK.seed, SK.prf and PK.seed, 16 bytes each.
constexpr std::size_t kSphincsSeedBytes = 48;

// The SLH-DSA-SHA2-128s secret key of a 48-byte seed.
SecretKey
sphincsSecretKey(std::array<std::uint8_t, kSphincsSeedBytes> const& seed)
{
    std::array<std::uint8_t, SecretKey::kSphincsSize> sk{};
    std::array<std::uint8_t, SecretKey::kSphincsSize / 2> pk{};
    if (slh_keygen_internal(
            sk.data(),
            pk.data(),
            seed.data(),
            seed.data() + 16,
            seed.data() + 32,
            &slh_dsa_sha2_128s) != 0)
    {
        secureErase(sk.data(), sk.size());
        logicError("generateSecretKey: SLH-DSA key generation failed");
    }
    SecretKey const result{Slice{sk.data(), sk.size()}};
    secureErase(sk.data(), sk.size());
    return result;
}

}  // namespace

SecretKey
randomSecretKey(KeyType type)
{
    if (type == KeyType::Sphincs)
    {
        std::array<std::uint8_t, kSphincsSeedBytes> seed{};
        beast::rngfill(seed.data(), seed.size(), cryptoPrng());
        auto sk = sphincsSecretKey(seed);
        secureErase(seed.data(), seed.size());
        return sk;
    }

    if (type != KeyType::Falcon)
        return randomSecretKey();

    std::uint8_t pk[PublicKey::kFalconSize];
    std::uint8_t buf[SecretKey::kFalconSize];
    if (PQCLEAN_FALCONPADDED512_CLEAN_crypto_sign_keypair(pk, buf) != 0)
        logicError("randomSecretKey: Falcon key generation failed");
    SecretKey const sk(Slice{buf, sizeof(buf)});
    secureErase(buf, sizeof(buf));
    return sk;
}

namespace {

// Domain of a seeded Falcon key: absorbed by SHAKE256 before the seed bytes.
constexpr std::string_view kFalconSeedDomain = "XRPL Falcon-512 key";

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

    if (type == KeyType::Sphincs)
    {
        std::array<std::uint8_t, kSphincsSeedDomain.size() + kSeedBytes> input{};
        std::memcpy(input.data(), kSphincsSeedDomain.data(), kSphincsSeedDomain.size());
        std::memcpy(input.data() + kSphincsSeedDomain.size(), seed.data(), kSeedBytes);

        std::array<std::uint8_t, kSphincsSeedBytes> keySeed{};
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> const ctx(
            EVP_MD_CTX_new(), &EVP_MD_CTX_free);
        bool const hashed = ctx && EVP_DigestInit_ex(ctx.get(), EVP_shake256(), nullptr) == 1 &&
            EVP_DigestUpdate(ctx.get(), input.data(), input.size()) == 1 &&
            EVP_DigestFinalXOF(ctx.get(), keySeed.data(), keySeed.size()) == 1;
        secureErase(input.data(), input.size());
        if (!hashed)
            logicError("generateSecretKey: SHAKE256 failed");

        auto sk = sphincsSecretKey(keySeed);
        secureErase(keySeed.data(), keySeed.size());
        return sk;
    }

    logicError("generateSecretKey: unknown key type");
}

PublicKey
derivePublicKey(KeyType type, SecretKey const& sk)
{
    auto const* const algorithm = keyAlgorithm(type);
    if (algorithm == nullptr || algorithm->operations->derivePublic == nullptr)
        logicError("derivePublicKey: bad key type");

    return algorithm->operations->derivePublic(sk);
}

std::size_t
secretKeySize(KeyType type)
{
    switch (type)
    {
        case KeyType::Secp256k1:
        case KeyType::Ed25519:
            return SecretKey::kSize;
        case KeyType::Falcon:
            return SecretKey::kFalconSize;
        case KeyType::Sphincs:
            return SecretKey::kSphincsSize;
    }
    return 0;
}

bool
isSecretKeySize(std::size_t size)
{
    return std::ranges::any_of(kKeyAlgorithms, [size](auto const& algorithm) {
        return secretKeySize(algorithm.type) == size;
    });
}

std::optional<PublicKey>
tryDerivePublicKey(KeyType type, SecretKey const& sk)
{
    // derivePublicKey calls logicError, which aborts, for a secp256k1 secret that is not a valid
    // scalar (zero, or not below the group order), and for a secret of the wrong size; refuse
    // those first.
    if (sk.size() != secretKeySize(type))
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
    if (!isSecretKeySize(result.size()))
    {
        secureErase(result.data(), result.size());
        return std::nullopt;
    }
    SecretKey sk(makeSlice(result));
    secureErase(result.data(), result.size());
    return sk;
}

}  // namespace xrpl
