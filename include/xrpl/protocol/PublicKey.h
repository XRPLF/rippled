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
#include <array>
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

    // A copy shares the bytes of a long key, so a move is a copy.
    PublicKey(PublicKey const&) noexcept = default;
    PublicKey&
    operator=(PublicKey const&) noexcept = default;

    /**
     * Create a public key.
     *
     * Preconditions:
     *     keyAlgorithmOf(slice) != nullptr, or the slice is an account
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
 * The lookup reads no rules, so it accepts a key whose algorithm needs an
 * amendment. A site with a ledger calls isKeyAllowed() with the rules of the
 * ledger.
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
 * Returns true if the Ed25519 key encoding is one of the known invalid
 * encodings rejected under the fixCleanup3_5_0 amendment.
 * Returns false for non-Ed25519 keys (wrong prefix or size).
 */
[[nodiscard]] bool
isWeakEd25519Key(Slice const keyData);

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
// Known invalid Ed25519 key encodings rejected by isWeakEd25519Key().
// Each entry is a 33-byte key (0xED prefix + 32-byte y-coordinate).
using Ed25519EncodedPoint = std::array<std::uint8_t, 33>;
inline constexpr auto kEd25519SmallOrderPoints = std::to_array<Ed25519EncodedPoint>({
    {
        0xED, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    },
    {
        0xED, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    },
    {
        0xED, 0xEC, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F,
    },
    {
        0xED, 0xEC, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    },
    {
        0xED, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    },
    {
        0xED, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    },
    {
        0xED, 0x26, 0xE8, 0x95, 0x8F, 0xC2, 0xB2, 0x27, 0xB0, 0x45, 0xC3,
        0xF4, 0x89, 0xF2, 0xEF, 0x98, 0xF0, 0xD5, 0xDF, 0xAC, 0x05, 0xD3,
        0xC6, 0x33, 0x39, 0xB1, 0x38, 0x02, 0x88, 0x6D, 0x53, 0xFC, 0x05,
    },
    {
        0xED, 0xC7, 0x17, 0x6A, 0x70, 0x3D, 0x4D, 0xD8, 0x4F, 0xBA, 0x3C,
        0x0B, 0x76, 0x0D, 0x10, 0x67, 0x0F, 0x2A, 0x20, 0x53, 0xFA, 0x2C,
        0x39, 0xCC, 0xC6, 0x4E, 0xC7, 0xFD, 0x77, 0x92, 0xAC, 0x03, 0x7A,
    },
    {
        0xED, 0x26, 0xE8, 0x95, 0x8F, 0xC2, 0xB2, 0x27, 0xB0, 0x45, 0xC3,
        0xF4, 0x89, 0xF2, 0xEF, 0x98, 0xF0, 0xD5, 0xDF, 0xAC, 0x05, 0xD3,
        0xC6, 0x33, 0x39, 0xB1, 0x38, 0x02, 0x88, 0x6D, 0x53, 0xFC, 0x85,
    },
    {
        0xED, 0xC7, 0x17, 0x6A, 0x70, 0x3D, 0x4D, 0xD8, 0x4F, 0xBA, 0x3C,
        0x0B, 0x76, 0x0D, 0x10, 0x67, 0x0F, 0x2A, 0x20, 0x53, 0xFA, 0x2C,
        0x39, 0xCC, 0xC6, 0x4E, 0xC7, 0xFD, 0x77, 0x92, 0xAC, 0x03, 0xFA,
    },
});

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
