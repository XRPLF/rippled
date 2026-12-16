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
#include <xrpl/protocol/detail/SecretKeyBytes.h>
#include <xrpl/protocol/detail/falcon.h>
#include <xrpl/protocol/detail/secp256k1.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>

#include <boost/utility/string_view.hpp>

#include <secp256k1.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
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

namespace detail {

SecretKeyBytes::SecretKeyBytes(Slice const& bytes) : size_(bytes.size())
{
    if (size_ <= kInlineSize)
    {
        // The data pointer of an empty slice can be null.
        if (!bytes.empty())
            std::memcpy(inline_, bytes.data(), size_);
        return;
    }

    heap_ = std::make_unique_for_overwrite<std::uint8_t[]>(size_);
    std::memcpy(heap_.get(), bytes.data(), size_);
}

SecretKeyBytes::SecretKeyBytes(SecretKeyBytes const& other)
    : SecretKeyBytes(Slice{other.data(), other.size()})
{
}

SecretKeyBytes&
SecretKeyBytes::operator=(SecretKeyBytes const& other)
{
    if (this != &other)
    {
        // The copy is made first: if it throws, this object keeps its bytes.
        SecretKeyBytes copy{other};
        *this = std::move(copy);
    }
    return *this;
}

SecretKeyBytes::SecretKeyBytes(SecretKeyBytes&& other) noexcept
    : heap_(std::move(other.heap_)), size_(other.size_)
{
    std::memcpy(inline_, other.inline_, kInlineSize);
    secureErase(other.inline_, kInlineSize);
    other.size_ = kInlineSize;
}

SecretKeyBytes&
SecretKeyBytes::operator=(SecretKeyBytes&& other) noexcept
{
    if (this != &other)
    {
        if (heap_)
            secureErase(heap_.get(), size_);
        heap_ = std::move(other.heap_);
        size_ = other.size_;
        std::memcpy(inline_, other.inline_, kInlineSize);
        secureErase(other.inline_, kInlineSize);
        other.size_ = kInlineSize;
    }
    return *this;
}

SecretKeyBytes::~SecretKeyBytes()
{
    if (heap_)
        secureErase(heap_.get(), size_);
    secureErase(inline_, kInlineSize);
}

}  // namespace detail

SecretKey::SecretKey(std::array<std::uint8_t, kSize> const& key)
    : bytes_(Slice{key.data(), key.size()})
{
}

// Refuse a slice that is not a secret key before its bytes are copied.
static Slice
checkedSecretKey(Slice const& slice)
{
    if (!isSecretKeySize(slice.size()))
        logicError("SecretKey::SecretKey: invalid size");
    return slice;
}

SecretKey::SecretKey(Slice const& slice) : bytes_(checkedSecretKey(slice))
{
}

void
SecretKey::swap(SecretKey& other) noexcept
{
    std::swap(bytes_, other.bytes_);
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

std::pair<PublicKey, SecretKey>
secp256k1KeyPairFromSeed(Seed const& seed)
{
    Generator const g(seed);
    return g(0);
}

}  // namespace detail

Buffer
signDigest(PublicKey const& pk, SecretKey const& sk, UInt256 const& digest)
{
    auto const* const algorithm = keyAlgorithmOf(pk);
    if (algorithm == nullptr || algorithm->operations->signDigest == nullptr)
        logicError("signDigest: the algorithm of this key cannot sign a digest");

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

SecretKey
randomSecretKey(KeyType type)
{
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

std::optional<PublicKey>
tryDerivePublicKey(KeyType type, SecretKey const& sk)
{
    // derivePublicKey calls logicError, which aborts, for a secp256k1 secret that is not a valid
    // scalar (zero, or not below the group order), and for a secret of the wrong size; refuse
    // those first.
    if (type != KeyType::Falcon && sk.size() != SecretKey::kSize)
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
    auto const* const algorithm = keyAlgorithm(type);
    if (algorithm == nullptr || algorithm->operations->keyPairFromSeed == nullptr)
        logicError("generateKeyPair: unknown key type");

    return algorithm->operations->keyPairFromSeed(seed);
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
