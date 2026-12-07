#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STBlob.h>
#include <xrpl/protocol/STExchange.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/detail/KeyBytes.h>
#include <xrpl/protocol/json_get_or_throw.h>
#include <xrpl/protocol/tokens.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>

namespace xrpl {

/**
 * A public key.
 *
 * Public keys are used in the public-key cryptography
 * system used to verify signatures attached to messages.
 *
 * The format of the public key is XRPL specific,
 * information needed to determine the cryptosystem
 * parameters used is stored inside the key.
 *
 * The size of a key, and its first byte when the row has header bytes,
 * select its row of key_algorithms.macro; no two rows accept one key.
 *
 * A PublicKey also holds a reference to a key form published in the ledger
 * (see KeyForm.h): an account reference or a validator reference. A
 * reference has no row and verifies no signature.
 */
class PublicKey
{
private:
    detail::KeyBytes bytes_;

public:
    using const_iterator = std::uint8_t const*;

public:
    PublicKey() = delete;

    /**
     * Create a public key.
     *
     * Preconditions:
     *     publicKeyType(slice) != std::nullopt, or the slice is an account
     *     reference or a validator reference
     */
    explicit PublicKey(Slice const& slice);

    [[nodiscard]] std::uint8_t const*
    data() const noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] std::size_t
    size() const noexcept
    {
        return bytes_.size();
    }

    [[nodiscard]] const_iterator
    begin() const noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] const_iterator
    cbegin() const noexcept
    {
        return bytes_.data();
    }

    [[nodiscard]] const_iterator
    end() const noexcept
    {
        return bytes_.data() + bytes_.size();
    }

    [[nodiscard]] const_iterator
    cend() const noexcept
    {
        return bytes_.data() + bytes_.size();
    }

    [[nodiscard]] Slice
    slice() const noexcept
    {
        return {bytes_.data(), bytes_.size()};
    }

    operator Slice() const noexcept
    {
        return slice();
    }
};

/**
 * Print the public key to a stream.
 */
std::ostream&
operator<<(std::ostream& os, PublicKey const& pk);

inline bool
operator==(PublicKey const& lhs, PublicKey const& rhs)
{
    return lhs.size() == rhs.size() && std::memcmp(lhs.data(), rhs.data(), lhs.size()) == 0;
}

inline bool
operator<(PublicKey const& lhs, PublicKey const& rhs)
{
    return std::lexicographical_compare(
        lhs.data(), lhs.data() + lhs.size(), rhs.data(), rhs.data() + rhs.size());
}

template <class Hasher>
void
hash_append(Hasher& h, PublicKey const& pk)
{
    h(pk.data(), pk.size());
}

template <>
struct STExchange<STBlob, PublicKey>
{
    explicit STExchange() = default;

    using value_type = PublicKey;

    static void
    get(std::optional<value_type>& t, STBlob const& u)
    {
        t.emplace(Slice(u.data(), u.size()));
    }

    static std::unique_ptr<STBlob>
    set(SField const& f, PublicKey const& t)
    {
        return std::make_unique<STBlob>(f, t.data(), t.size());
    }
};

//------------------------------------------------------------------------------

inline std::string
toBase58(TokenType type, PublicKey const& pk)
{
    return encodeBase58Token(type, pk.data(), pk.size());
}

template <>
std::optional<PublicKey>
parseBase58(TokenType type, std::string const& s);

/**
 * Returns the type of public key.
 *
 * Reads no amendment.
 *
 * @return std::nullopt If the public key does not
 *         represent a known type, or is a reference.
 */
/** @{ */
[[nodiscard]] std::optional<KeyType>
publicKeyType(Slice const& slice);

[[nodiscard]] inline std::optional<KeyType>
publicKeyType(PublicKey const& publicKey)
{
    return publicKeyType(publicKey.slice());
}
/** @} */

class Rules;

/**
 * Returns the type of a public key that the rules of a ledger accept.
 *
 * @param slice The bytes of a public key.
 * @param rules The rules of the ledger.
 * @return std::nullopt if the public key does not represent a known type, if
 *         its row needs an amendment that `rules` does not enable, or if it
 *         is a reference.
 */
[[nodiscard]] std::optional<KeyType>
publicKeyType(Slice const& slice, Rules const& rules);

/**
 * Verify a signature on the digest of a message.
 *
 * @param publicKey The key of the signer.
 * @param digest The digest that was signed.
 * @param sig The signature.
 * @param mustBeFullyCanonical `true` to refuse a signature that is valid but
 *        not in the one form that the algorithm calls fully canonical.
 * @return `true` if `sig` is a signature of `digest` by the key. `false` if
 *         the key is a reference or its algorithm cannot verify a digest.
 */
[[nodiscard]] bool
verifyDigest(
    PublicKey const& publicKey,
    UInt256 const& digest,
    Slice const& sig,
    bool mustBeFullyCanonical = true) noexcept;

/**
 * Verify a signature on a message.
 *
 * @param publicKey The key of the signer.
 * @param m The message that was signed.
 * @param sig The signature.
 * @return `true` if `sig` is a signature of `m` by the key. `false` if the
 *         algorithm of the key cannot verify a message.
 */
[[nodiscard]] bool
verify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept;

/**
 * Calculate the 160-bit node ID from a node public key.
 */
NodeID
calcNodeID(PublicKey const&);

/**
 * The validator reference that names a signing key in proposals and
 * validations: 0xF2 and SHA-512-half of the key form (makeKeyForm).
 *
 * @param signingKey A validator signing key.
 * @return The validator reference of a key whose row has a key form;
 *         std::nullopt for a key of any other row and for a reference.
 */
[[nodiscard]] std::optional<PublicKey>
validatorReference(PublicKey const& signingKey);

// VFALCO This belongs in AccountID.h but
//        is here because of header issues
/**
 * Calculate the AccountID of a public key: RIPEMD-160 of SHA-256 of its
 * bytes, or, for an account reference, the key id that it carries.
 */
AccountID
calcAccountID(PublicKey const& pk);

inline std::string
getFingerprint(
    beast::ip::Endpoint const& address,
    std::optional<PublicKey> const& publicKey = std::nullopt,
    std::optional<std::string> const& id = std::nullopt)
{
    std::stringstream ss;
    ss << "IP Address: " << address;
    if (publicKey.has_value())
    {
        ss << ", Public Key: " << toBase58(TokenType::NodePublic, *publicKey);
    }
    if (id.has_value())
    {
        ss << ", Id: " << id.value();
    }
    return ss.str();
}
}  // namespace xrpl

//------------------------------------------------------------------------------

namespace json {
template <>
inline xrpl::PublicKey
getOrThrow(json::Value const& v, xrpl::SField const& field)
{
    using namespace xrpl;
    std::string const b58 = getOrThrow<std::string>(v, field);
    if (auto pubKeyBlob = strUnHex(b58);
        pubKeyBlob.has_value() && publicKeyType(makeSlice(*pubKeyBlob)))
    {
        return PublicKey{makeSlice(*pubKeyBlob)};
    }
    for (auto const tokenType : {TokenType::NodePublic, TokenType::AccountPublic})
    {
        if (auto const pk = parseBase58<PublicKey>(tokenType, b58))
            return *pk;
    }
    Throw<JsonTypeMismatchError>(field.getJsonName(), "PublicKey");
}
}  // namespace json
