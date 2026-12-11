#pragma once

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyAlgorithm.h>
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
 * A uov public key has 46,591 bytes, and a PublicKey never holds it. It
 * holds one of the two references to the key's 46,593-byte key form (see
 * UOVKey.h): a 21 byte account reference, 0xF1 followed by the key id,
 * which has no row, or a 33 byte validator reference, 0xF2 followed by the
 * key hash.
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
     *     publicKeyType(slice) != std::nullopt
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

/**
 * The Base58 token form of a secp256k1 or Ed25519 key.
 *
 * A uov reference has no Base58 form: passing one is a contract violation.
 * toNodePublicText gives the text of a node or validator key of any type.
 *
 * @param type The token type of the text.
 * @param pk The key; not a uov reference.
 * @return The Base58 text.
 */
std::string
toBase58(TokenType type, PublicKey const& pk);

/**
 * The text of a node or validator key: its Base58 NodePublic form, or the
 * hex of a uov reference, which has no Base58 form.
 *
 * @param pk The key.
 * @return The text.
 */
[[nodiscard]] std::string
toNodePublicText(PublicKey const& pk);

/**
 * Parse the text of a node or validator key, as toNodePublicText writes it.
 *
 * @param s A Base58 NodePublic key, or the 66 hex characters of a uov
 *        validator reference.
 * @return The key, or nullopt when `s` is neither. The Base58 form of a uov
 *         reference is refused.
 */
[[nodiscard]] std::optional<PublicKey>
parseNodePublicText(std::string const& s);

template <>
std::optional<PublicKey>
parseBase58(TokenType type, std::string const& s);

/**
 * Returns the type of public key.
 *
 * The type is read from the length first, then from the first byte: 33
 * bytes with 0x02 or 0x03 is secp256k1, with 0xED Ed25519, with 0xF2 a uov
 * validator reference; 21 bytes with 0xF1 is a uov account reference. The 46,593-byte uov key form
 * is not a PublicKey; uov::keyFormParameterSet reads its type.
 *
 * Reads no amendment: the result is KeyType::UOV for a reference whether
 * QuantumUOV is enabled or not. A caller that takes a key from outside uses
 * publicKeyType(slice, rules), isSigningKey or isKeyAllowed.
 *
 * @return std::nullopt If the public key does not
 *         represent a known type.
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
 * Returns the type of a public key that signs for an account under the rules
 * of a ledger.
 *
 * @param slice The bytes of a public key.
 * @param rules The rules of the ledger.
 * @return std::nullopt if the public key does not represent a known type, if
 *         its type signs for no account, or if its type needs an amendment
 *         that `rules` does not enable. A uov reference gives std::nullopt
 *         under any rules: it is resolved and verified with the functions of
 *         UOVKey.h, not as a PublicKey, each behind its own
 *         featureQuantumUOV check.
 */
[[nodiscard]] std::optional<KeyType>
publicKeyType(Slice const& slice, Rules const& rules);

/**
 * Whether a key may sign a transaction: a secp256k1 or ed25519 key, or, while
 * QuantumUOV is enabled, an account reference.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return true when signingKeyAccountID(key, rules) names an account.
 */
[[nodiscard]] bool
isSigningKey(Slice const& key, Rules const& rules);

/**
 * The account that a transaction's signing key names: the account of a
 * secp256k1 or ed25519 key, or, while QuantumUOV is enabled, the key id of an
 * account reference. Any other key, a validator reference among them, names
 * none. Transaction signature checks and signer resolution both use this rule.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return The account, or std::nullopt when `key` names none.
 */
[[nodiscard]] std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules);

/**
 * The key that names a uov key form: its 33 byte validator reference
 * (uov::makeValidatorReference).
 *
 * @param keyForm A uov key form (uov::isKeyForm).
 * @return The validator reference of `keyForm`, as a key.
 */
[[nodiscard]] PublicKey
validatorReferenceKey(Slice const& keyForm);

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
 * The algorithm of the key must be able to verify a digest. If it cannot,
 * the program stops.
 *
 * @param publicKey The key of the signer.
 * @param digest The digest that was signed.
 * @param sig The signature.
 * @param mustBeFullyCanonical `true` to refuse a signature that is valid but
 *        not in the one form that the algorithm calls fully canonical.
 * @return `true` if `sig` is a signature of `digest` by the key.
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
 *         algorithm of the key cannot verify a message. A uov reference
 *         verifies nothing: uov::verify verifies with the key form the
 *         reference resolves to.
 */
[[nodiscard]] bool
verify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept;

/**
 * Calculate the 160-bit node ID from a node public key.
 */
NodeID
calcNodeID(PublicKey const&);

// VFALCO This belongs in AccountID.h but
//        is here because of header issues
/**
 * Calculate the AccountID of a public key: RIPEMD-160 of SHA-256 of its
 * bytes, or, for a uov account reference, the key id that it carries.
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
    // A classical key only: no caller takes a uov reference.
    if (auto pubKeyBlob = strUnHex(b58); pubKeyBlob.has_value() &&
        isKeyAllowed(makeSlice(*pubKeyBlob), KeyRole::Account, EnabledAlgorithms::alwaysEnabled()))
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
