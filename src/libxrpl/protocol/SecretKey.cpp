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
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/detail/DilithiumAlgorithm.h>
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
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>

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
    secureErase(buf_, kSize);
    std::memcpy(buf_, other.buf_, kSize);
    secureErase(other.buf_, kSize);
    return *this;
}

void
SecretKey::swap(SecretKey& other) noexcept
{
    dilithium_.swap(other.dilithium_);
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
    // The account reference of a uov key has no row of the table. It names a
    // UovIp key, the only uov type; `sk` holds its 32 byte seed.
    if (pq::isKeyReference(pk.slice()))
    {
        auto const sig = pq::sign(pq::KeyType::UovIp, Slice(sk.data(), sk.size()), m);
        if (!sig)
            logicError("sign: uov signing failed");
        return Buffer{sig->data(), sig->size()};
    }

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
    if (type != KeyType::Dilithium)
        return randomSecretKey();

    std::uint8_t pk[PublicKey::kDilithiumSize];
    std::uint8_t buf[SecretKey::kDilithiumSize];
    detail::dilithiumRandomKeypair(pk, buf);
    SecretKey const sk(Slice{buf, SecretKey::kDilithiumSize});
    secureErase(buf, sizeof(buf));
    return sk;
}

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

    if (type == KeyType::Dilithium)
    {
        std::uint8_t pk[PublicKey::kDilithiumSize];
        std::uint8_t buf[SecretKey::kDilithiumSize];
        auto key = sha512HalfS(Slice(seed.data(), seed.size()));
        detail::dilithiumKeypairFromSeed(pk, buf, key.data());
        SecretKey const sk{Slice{buf, SecretKey::kDilithiumSize}};
        secureErase(buf, SecretKey::kDilithiumSize);
        secureErase(key.data(), key.size());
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
    // scalar (zero, or not below the group order), so refuse that secret first.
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
    if (result.size() != SecretKey::kSize && result.size() != SecretKey::kDilithiumSize)
        return std::nullopt;
    SecretKey sk(makeSlice(result));
    secureErase(result.data(), result.size());
    return sk;
}

}  // namespace xrpl
