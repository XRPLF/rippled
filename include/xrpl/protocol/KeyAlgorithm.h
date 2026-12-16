#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/Feature.h>  // IWYU pragma: keep
#include <xrpl/protocol/KeyType.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>

namespace xrpl {

class Buffer;
class PublicKey;
class Rules;
class SecretKey;
class Seed;
class Slice;

/**
 * A job that a public key does.
 *
 * A key algorithm names the roles its keys can have. A site that takes a key
 * names the roles it accepts. A value holds one role, or more than one when
 * roles are joined with `|`.
 */
enum class KeyRole : std::uint8_t {
    /**
     * Signs the transactions of an account.
     */
    Account = 1 << 0,
    /**
     * Is the master key of a validator: it signs the validator's manifests.
     */
    ValidatorMaster = 1 << 1,
    /**
     * Is the signing key of a validator: it signs validations and proposals.
     */
    ValidatorSigning = 1 << 2,
    /**
     * Is a key of a validator list publisher.
     */
    PublisherKey = 1 << 3,
    /**
     * Identifies a node to its peers: it signs the handshake.
     */
    NodeIdentity = 1 << 4,
};

/**
 * The union of two sets of roles.
 *
 * @param lhs One set of roles.
 * @param rhs The other set of roles.
 * @return A value with every role of both sets.
 */
[[nodiscard]] constexpr KeyRole
operator|(KeyRole lhs, KeyRole rhs)
{
    return static_cast<KeyRole>(
        static_cast<std::underlying_type_t<KeyRole>>(lhs) |
        static_cast<std::underlying_type_t<KeyRole>>(rhs));
}

/**
 * Check whether two sets of roles share a role.
 *
 * @param lhs One set of roles.
 * @param rhs The other set of roles.
 * @return `true` if a role is in both sets.
 */
[[nodiscard]] constexpr bool
intersects(KeyRole lhs, KeyRole rhs)
{
    return (static_cast<std::underlying_type_t<KeyRole>>(lhs) &
            static_cast<std::underlying_type_t<KeyRole>>(rhs)) != 0;
}

/**
 * The cryptography of one signature algorithm.
 *
 * A pointer is null when the algorithm does not have the operation.
 */
struct KeyOperations
{
    /**
     * Sign a digest.
     */
    Buffer (*signDigest)(SecretKey const& sk, UInt256 const& digest);

    /**
     * Verify a signature on a digest.
     */
    bool (*verifyDigest)(
        PublicKey const& pk,
        UInt256 const& digest,
        Slice const& sig,
        bool mustBeFullyCanonical) noexcept;

    /**
     * Sign a message.
     */
    Buffer (*signMessage)(PublicKey const& pk, SecretKey const& sk, Slice const& m);

    /**
     * Verify a signature on a message.
     */
    bool (*verifyMessage)(PublicKey const& pk, Slice const& m, Slice const& sig) noexcept;

    /**
     * Derive the public key of a secret key.
     */
    PublicKey (*derivePublic)(SecretKey const& sk);

    /**
     * Derive a key pair from a seed. A row with KeyRole::Account sets it.
     */
    std::pair<PublicKey, SecretKey> (*keyPairFromSeed)(Seed const& seed);
};

/**
 * How a signed object carries a public key of an algorithm.
 *
 * The key form of a key is the byte string that publishes the key: see
 * <xrpl/protocol/KeyForm.h>. A reference names a published key form.
 */
enum class KeyCarriage : std::uint8_t {
    /**
     * A signed object carries the key itself. The key has no key form.
     */
    Inline,
    /**
     * A signed object carries the key itself or a reference to its
     * published key form.
     */
    ReferenceAllowed,
    /**
     * A signed object carries only a reference. The key form travels in the
     * fields made for it.
     */
    ReferenceRequired,
};

/**
 * The bytes that the key id of a key is the RIPEMD-160 of the SHA-256 of.
 */
enum class KeyIdRule : std::uint8_t {
    /**
     * The key alone.
     */
    RawKey,
    /**
     * The key form of the key.
     */
    KeyForm,
};

/**
 * The data of one signature algorithm: a row of key_algorithms.macro.
 */
struct KeyAlgorithm
{
    /**
     * The key type of the algorithm.
     */
    KeyType type;
    /**
     * The size of a public key, with its header byte if it has one.
     */
    std::size_t publicKeySize;
    /**
     * The first bytes a public key of this algorithm can have. Empty when the
     * keys have no header byte: the size alone then identifies the key.
     */
    std::span<std::uint8_t const> headers;
    /**
     * The smallest signature size that a size check accepts before the
     * signature is verified.
     */
    std::size_t minSignatureSize;
    /**
     * The size of the largest signature.
     */
    std::size_t maxSignatureSize;
    /**
     * The roles a key of this algorithm can have.
     */
    KeyRole roles;
    /**
     * The amendment that enables the algorithm, or null when it needs none.
     */
    UInt256 const* amendment;
    /**
     * The type byte of the key form of a key. 0 when the keys have no key
     * form.
     */
    std::uint8_t keyFormType;
    /**
     * How a signed object carries a key of this algorithm.
     */
    KeyCarriage carriage;
    /**
     * The bytes that the key id of a key is the hash of.
     */
    KeyIdRule keyIdRule;
    /**
     * The size of the bytes a SecretKey of this algorithm holds.
     */
    std::size_t secretKeySize;
    /**
     * The cryptography of the algorithm.
     */
    KeyOperations const* operations;
};

namespace detail {

/**
 * The header list of a row of key_algorithms.macro.
 *
 * @param h The first bytes a public key of the row can have; none when the
 *          keys have no header byte.
 * @return The bytes, in the order given.
 */
template <class... H>
[[nodiscard]] consteval std::array<std::uint8_t, sizeof...(H)>
makeHeaders(H... h)
{
    return {static_cast<std::uint8_t>(h)...};
}

#pragma push_macro("KEY_ALGORITHM")
#undef KEY_ALGORITHM
#pragma push_macro("KEY_ALGORITHM_UNWRAP")
#undef KEY_ALGORITHM_UNWRAP

#define KEY_ALGORITHM_UNWRAP(...) __VA_ARGS__
#define KEY_ALGORITHM(type, value, name, publicKeySize, headers, ...)                   \
    inline constexpr auto k##type##Headers = makeHeaders(KEY_ALGORITHM_UNWRAP headers); \
    extern KeyOperations const k##type##Operations;

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM

}  // namespace detail

/**
 * Every signature algorithm this build has, in the order of the macro file.
 */
inline constexpr std::array kKeyAlgorithms{
#define KEY_ALGORITHM(            \
    type,                         \
    value,                        \
    name,                         \
    publicKeySize,                \
    headers,                      \
    minSignatureSize,             \
    maxSignatureSize,             \
    roles,                        \
    amendment,                    \
    keyFormType,                  \
    carriage,                     \
    keyIdRule,                    \
    secretKeySize)                \
    KeyAlgorithm{                 \
        KeyType::type,            \
        publicKeySize,            \
        detail::k##type##Headers, \
        minSignatureSize,         \
        maxSignatureSize,         \
        roles,                    \
        amendment,                \
        keyFormType,              \
        carriage,                 \
        keyIdRule,                \
        secretKeySize,            \
        &detail::k##type##Operations},

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#undef KEY_ALGORITHM_UNWRAP
#pragma pop_macro("KEY_ALGORITHM_UNWRAP")
#pragma pop_macro("KEY_ALGORITHM")
};

// keyAlgorithmOf() matches at most one row to a key: no two rows share a
// (publicKeySize, header) pair, and a row with no header shares its
// publicKeySize with no other row.
static_assert([] {
    for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
    {
        for (std::size_t j = i + 1; j != kKeyAlgorithms.size(); ++j)
        {
            auto const& lhs = kKeyAlgorithms[i];
            auto const& rhs = kKeyAlgorithms[j];
            if (lhs.publicKeySize != rhs.publicKeySize)
                continue;
            if (lhs.headers.empty() || rhs.headers.empty())
                return false;
            if (std::ranges::find_first_of(lhs.headers, rhs.headers) != lhs.headers.end())
                return false;
        }
    }
    return true;
}());

// A row has a key form exactly when a signed object can carry a reference to
// it, and a type byte names one row.
static_assert([] {
    for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
    {
        auto const& row = kKeyAlgorithms[i];
        if ((row.carriage == KeyCarriage::Inline) != (row.keyFormType == 0))
            return false;
        for (std::size_t j = i + 1; j != kKeyAlgorithms.size(); ++j)
        {
            if (row.keyFormType != 0 && row.keyFormType == kKeyAlgorithms[j].keyFormType)
                return false;
        }
    }
    return true;
}());

/**
 * A set of rows of kKeyAlgorithms.
 *
 * A site that takes a key names the set of algorithms it accepts: the ones
 * that need no amendment, every one this build has, or the ones the rules of
 * a ledger enable. A site with a ledger passes its rules as the set.
 */
class EnabledAlgorithms
{
    std::uint32_t rows_ = 0;

    static_assert(kKeyAlgorithms.size() <= 32);

public:
    /**
     * A set with no algorithm.
     */
    constexpr EnabledAlgorithms() = default;

    /**
     * The algorithms a ledger accepts: those that need no amendment and
     * those whose amendment `rules` enables.
     *
     * @param rules The rules of the ledger.
     */
    // Implicit, so that a site with a ledger passes its rules as the set.
    // NOLINTNEXTLINE(google-explicit-constructor)
    EnabledAlgorithms(Rules const& rules);

    /**
     * The algorithms that need no amendment.
     *
     * @return The set of those algorithms.
     */
    [[nodiscard]] static constexpr EnabledAlgorithms
    alwaysEnabled()
    {
        EnabledAlgorithms result;
        for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
        {
            if (kKeyAlgorithms[i].amendment == nullptr)
                result.rows_ |= std::uint32_t{1} << i;
        }
        return result;
    }

    /**
     * Every algorithm this build has.
     *
     * @return The set of all rows of kKeyAlgorithms.
     */
    [[nodiscard]] static constexpr EnabledAlgorithms
    compiled()
    {
        EnabledAlgorithms result;
        for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
            result.rows_ |= std::uint32_t{1} << i;
        return result;
    }

    /**
     * Check whether the set has an algorithm.
     *
     * @param algorithm An element of kKeyAlgorithms.
     * @return `true` if the set has the algorithm. `false` for an object
     *         that is not an element of kKeyAlgorithms.
     */
    [[nodiscard]] constexpr bool
    contains(KeyAlgorithm const& algorithm) const
    {
        for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
        {
            if (&kKeyAlgorithms[i] == &algorithm)
                return (rows_ & (std::uint32_t{1} << i)) != 0;
        }
        return false;
    }
};

/**
 * The size of the largest signature an algorithm of a set makes.
 *
 * @param enabled The set of algorithms.
 * @return The size in bytes, or 0 for an empty set.
 */
[[nodiscard]] constexpr std::size_t
maxSignatureSize(EnabledAlgorithms enabled)
{
    std::size_t result = 0;
    for (auto const& algorithm : kKeyAlgorithms)
    {
        if (enabled.contains(algorithm))
            result = std::max(result, algorithm.maxSignatureSize);
    }
    return result;
}

/**
 * The size of the largest public key an algorithm of a set has.
 *
 * @param enabled The set of algorithms.
 * @return The size in bytes, or 0 for an empty set.
 */
[[nodiscard]] constexpr std::size_t
maxPublicKeySize(EnabledAlgorithms enabled)
{
    std::size_t result = 0;
    for (auto const& algorithm : kKeyAlgorithms)
    {
        if (enabled.contains(algorithm))
            result = std::max(result, algorithm.publicKeySize);
    }
    return result;
}

static_assert(!kKeyAlgorithms.empty());

/**
 * The size of the smallest public key an algorithm of this build has.
 *
 * @return The size in bytes.
 */
[[nodiscard]] constexpr std::size_t
minPublicKeySize()
{
    std::size_t result = kKeyAlgorithms.front().publicKeySize;
    for (auto const& algorithm : kKeyAlgorithms)
        result = std::min(result, algorithm.publicKeySize);
    return result;
}

/**
 * Check whether a secret key of an algorithm of this build has a size.
 *
 * @param size A size in bytes.
 * @return `true` if a row of kKeyAlgorithms has `size` as its secretKeySize.
 */
[[nodiscard]] constexpr bool
isSecretKeySize(std::size_t size)
{
    return std::ranges::contains(kKeyAlgorithms, size, &KeyAlgorithm::secretKeySize);
}

/**
 * Returns the algorithm of a key type.
 *
 * @param type The key type.
 * @return null if `type` is not a value of the enumeration.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithm(KeyType type);

/**
 * Returns the algorithm whose public keys have the size and the first byte
 * of `publicKey`. An algorithm whose keys have no header byte is matched by
 * the size alone.
 *
 * @param publicKey The bytes of a public key.
 * @return null if no algorithm has such keys.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithmOf(Slice const& publicKey);

/**
 * Returns the algorithm of `publicKey` if a site accepts the key.
 *
 * @param publicKey The bytes of a public key.
 * @param roles The roles the site accepts: the algorithm needs one of them.
 * @param enabled The algorithms the site accepts.
 * @return null if no algorithm has such keys, if the algorithm has none of
 *         `roles`, or if `enabled` does not have the algorithm.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithmFor(Slice const& publicKey, KeyRole roles, EnabledAlgorithms enabled);

/**
 * Check whether a site accepts a public key.
 *
 * @param publicKey The bytes of a public key.
 * @param roles The roles the site accepts: the algorithm needs one of them.
 * @param enabled The algorithms the site accepts.
 * @return `true` if an algorithm of `enabled` has such keys and has one of
 *         `roles`.
 */
[[nodiscard]] inline bool
isKeyAllowed(Slice const& publicKey, KeyRole roles, EnabledAlgorithms enabled)
{
    return keyAlgorithmFor(publicKey, roles, enabled) != nullptr;
}

}  // namespace xrpl
