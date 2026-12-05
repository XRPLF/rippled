#pragma once

#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace xrpl {

class Buffer;
class PublicKey;
class Rules;
class SecretKey;
class Slice;

/**
 * A job that a public key does.
 *
 * A key algorithm names the roles its keys can have. A site that takes a key
 * names the roles it accepts.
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
 * A set of KeyRole values.
 */
class KeyRoles
{
    std::uint8_t bits_;

public:
    /**
     * A set of one role.
     *
     * @param role The role of the set.
     */
    // Implicit, so that a site can pass one KeyRole where a set is taken.
    // NOLINTNEXTLINE(google-explicit-constructor)
    constexpr KeyRoles(KeyRole role) : bits_(static_cast<std::uint8_t>(role))
    {
    }

    /**
     * The union of two sets.
     *
     * @param other The other set.
     * @return A set with every role of both sets.
     */
    [[nodiscard]] constexpr KeyRoles
    operator|(KeyRoles other) const
    {
        other.bits_ |= bits_;
        return other;
    }

    /**
     * Check whether the two sets share a role.
     *
     * @param other The other set.
     * @return `true` if a role is in both sets.
     */
    [[nodiscard]] constexpr bool
    intersects(KeyRoles other) const
    {
        return (bits_ & other.bits_) != 0;
    }
};

/**
 * A set of two roles.
 *
 * @param lhs One role.
 * @param rhs The other role.
 * @return A set with both roles.
 */
[[nodiscard]] constexpr KeyRoles
operator|(KeyRole lhs, KeyRole rhs)
{
    return KeyRoles{lhs} | KeyRoles{rhs};
}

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
     * The name keyTypeFromString() and to_string() use.
     */
    std::string_view name;
    /**
     * The size of a public key, with its header byte if it has one.
     */
    std::size_t publicKeyBytes;
    /**
     * The first bytes a public key of this algorithm can have. Empty when the
     * keys have no header byte: the size alone then identifies the key.
     */
    std::span<std::uint8_t const> headers;
    /**
     * The size of the smallest signature.
     */
    std::size_t minSignatureBytes;
    /**
     * The size of the largest signature.
     */
    std::size_t maxSignatureBytes;
    /**
     * The roles a key of this algorithm can have.
     */
    KeyRoles roles;
    /**
     * The amendment that enables the algorithm, or null when it needs none.
     */
    UInt256 const* amendment;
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
#define KEY_ALGORITHM(type, value, name, publicKeyBytes, headers, ...) \
    inline constexpr auto k##type##Headers = makeHeaders(KEY_ALGORITHM_UNWRAP headers);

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
    publicKeyBytes,               \
    headers,                      \
    minSignatureBytes,            \
    maxSignatureBytes,            \
    roles,                        \
    amendment)                    \
    KeyAlgorithm{                 \
        KeyType::type,            \
        name,                     \
        publicKeyBytes,           \
        detail::k##type##Headers, \
        minSignatureBytes,        \
        maxSignatureBytes,        \
        roles,                    \
        amendment},

#include <xrpl/protocol/detail/key_algorithms.macro>

#undef KEY_ALGORITHM
#undef KEY_ALGORITHM_UNWRAP
#pragma pop_macro("KEY_ALGORITHM_UNWRAP")
#pragma pop_macro("KEY_ALGORITHM")
};

// keyAlgorithmOf() matches at most one row to a key: no two rows share a
// (publicKeyBytes, header) pair, and a row with no header shares its
// publicKeyBytes with no other row.
static_assert([] {
    for (std::size_t i = 0; i != kKeyAlgorithms.size(); ++i)
    {
        for (std::size_t j = i + 1; j != kKeyAlgorithms.size(); ++j)
        {
            auto const& lhs = kKeyAlgorithms[i];
            auto const& rhs = kKeyAlgorithms[j];
            if (lhs.publicKeyBytes != rhs.publicKeyBytes)
                continue;
            if (lhs.headers.empty() || rhs.headers.empty())
                return false;
            if (std::ranges::find_first_of(lhs.headers, rhs.headers) != lhs.headers.end())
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
 * a ledger enable.
 */
class EnabledAlgorithms
{
    std::uint32_t rows_ = 0;

    static_assert(kKeyAlgorithms.size() <= 32);

public:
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
     * The algorithms a ledger accepts.
     *
     * @param rules The rules of the ledger.
     * @return The set of the algorithms that need no amendment and of those
     *         whose amendment `rules` enables.
     */
    [[nodiscard]] static EnabledAlgorithms
    fromRules(Rules const& rules);

    /**
     * Check whether the set has an algorithm.
     *
     * @param algorithm An element of kKeyAlgorithms.
     * @return `true` if the set has the algorithm.
     */
    [[nodiscard]] constexpr bool
    contains(KeyAlgorithm const& algorithm) const
    {
        return (rows_ & (std::uint32_t{1} << (&algorithm - kKeyAlgorithms.data()))) != 0;
    }
};

/**
 * The size of the largest signature an algorithm of a set makes.
 *
 * @param enabled The set of algorithms.
 * @return The size in bytes, or 0 for an empty set.
 */
[[nodiscard]] constexpr std::size_t
maxSignatureBytes(EnabledAlgorithms enabled)
{
    std::size_t result = 0;
    for (auto const& algorithm : kKeyAlgorithms)
    {
        if (enabled.contains(algorithm))
            result = std::max(result, algorithm.maxSignatureBytes);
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
maxPublicKeyBytes(EnabledAlgorithms enabled)
{
    std::size_t result = 0;
    for (auto const& algorithm : kKeyAlgorithms)
    {
        if (enabled.contains(algorithm))
            result = std::max(result, algorithm.publicKeyBytes);
    }
    return result;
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
};

/**
 * Returns the operations of an algorithm.
 *
 * @param algorithm An element of kKeyAlgorithms.
 * @return The operations of that row.
 */
[[nodiscard]] KeyOperations const&
keyOperations(KeyAlgorithm const& algorithm);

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
 * Returns the algorithm of `publicKey` if a site may accept the key.
 *
 * @param publicKey The bytes of a public key.
 * @param roles The roles the site accepts: the algorithm needs one of them.
 * @param enabled The algorithms the site accepts.
 * @return null if no algorithm has such keys, if the algorithm has none of
 *         `roles`, or if `enabled` does not have the algorithm.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithmFor(Slice const& publicKey, KeyRoles roles, EnabledAlgorithms const& enabled);

}  // namespace xrpl
