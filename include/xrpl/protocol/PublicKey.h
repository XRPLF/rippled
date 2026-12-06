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
#include <xrpl/protocol/json_get_or_throw.h>
#include <xrpl/protocol/tokens.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <type_traits>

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
 * As of this writing four systems are supported:
 *
 *     secp256k1
 *     ed25519
 *     dilithium
 *     uov
 *
 * secp256k1 public keys consist of a 33 byte
 * compressed public key, with the lead byte equal
 * to 0x02 or 0x03.
 *
 * The ed25519 public keys consist of a 1 byte
 * prefix constant 0xED, followed by 32 bytes of
 * public key data.
 *
 * A dilithium (ML-DSA-44) public key has kDilithiumSize bytes, held on the
 * heap and shared by every copy.
 *
 * A uov public key has 46,591 bytes, so a PublicKey never holds it. It
 * holds one of the two references to the key's 46,593-byte key form (see
 * PQPublicKey.h): a 21 byte account reference, 0xF1 followed by the key id,
 * or a 33 byte validator reference, 0xF2 followed by the key hash.
 */
class PublicKey
{
protected:
    // Size of a secp256k1 or Ed25519 public key, and of a uov validator
    // reference. The only smaller key is the 21 byte uov account reference.
    static constexpr std::size_t kSize = 33;
    // The bytes of a Dilithium key, shared by every copy, or null for every other key. They are
    // on the heap so that a PublicKey stays small on the stack and in containers.
    std::shared_ptr<std::uint8_t const[]> dilithium_;
    // The bytes of every other key; a 21 byte uov account reference fills the first 21. All
    // zero for a Dilithium key.
    std::uint8_t buf_[kSize]{};
    // The length of the key in buf_: kSize, or 21 for a uov account reference.
    std::uint8_t size_ = kSize;

public:
    using const_iterator = std::uint8_t const*;

    /**
     * Size in bytes of every Dilithium (ML-DSA-44) public key.
     */
    static constexpr std::size_t kDilithiumSize = 1312;

    /**
     * Size in bytes of every Dilithium (ML-DSA-44) signature.
     */
    static constexpr std::size_t kDilithiumSignatureSize = 2420;

public:
    PublicKey() = delete;

    // A copy shares the Dilithium bytes, which never change. No move members are declared, so a
    // move copies and a moved-from key keeps its value.
    PublicKey(PublicKey const& other) noexcept = default;
    PublicKey&
    operator=(PublicKey const& other) noexcept = default;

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
        return dilithium_ ? dilithium_.get() : buf_;
    }

    [[nodiscard]] std::size_t
    size() const noexcept
    {
        return dilithium_ ? kDilithiumSize : size_;
    }

    [[nodiscard]] const_iterator
    begin() const noexcept
    {
        return data();
    }

    [[nodiscard]] const_iterator
    cbegin() const noexcept
    {
        return data();
    }

    [[nodiscard]] const_iterator
    end() const noexcept
    {
        return data() + size();
    }

    [[nodiscard]] const_iterator
    cend() const noexcept
    {
        return data() + size();
    }

    [[nodiscard]] Slice
    slice() const noexcept
    {
        return {data(), size()};
    }

    operator Slice() const noexcept
    {
        return slice();
    }
};

// A PublicKey of any type is a pointer, 33 bytes and a length, and a copy cannot throw.
static_assert(sizeof(PublicKey) <= 64, "PublicKey must stay small");
static_assert(std::is_nothrow_copy_constructible_v<PublicKey>, "PublicKey copy must not throw");

/**
 * Print the public key to a stream.
 */
std::ostream&
operator<<(std::ostream& os, PublicKey const& pk);

inline bool
operator==(PublicKey const& lhs, PublicKey const& rhs)
{
    return lhs.size() == rhs.size() && std::memcmp(lhs.data(), rhs.data(), rhs.size()) == 0;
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

enum class ECDSACanonicality { Canonical, FullyCanonical };

/**
 * Determines the canonicality of a signature.
 *
 * A canonical signature is in its most reduced form.
 * For example the R and S components do not contain
 * additional leading zeroes. However, even in
 * canonical form, (R,S) and (R,G-S) are both
 * valid signatures for message M.
 *
 * Therefore, to prevent malleability attacks we
 * define a fully canonical signature as one where:
 *
 *     R < G - S
 *
 * where G is the curve order.
 *
 * This routine returns std::nullopt if the format
 * of the signature is invalid (for example, the
 * points are encoded incorrectly).
 *
 * @return std::nullopt if the signature fails
 *         validity checks.
 *
 * @note Only the format of the signature is checked,
 *       no verification cryptography is performed.
 */
std::optional<ECDSACanonicality>
ecdsaCanonicality(Slice const& sig);

/**
 * Returns the type of public key.
 *
 * The type is read from the length first, then from the first byte: 33
 * bytes with 0x02 or 0x03 is secp256k1, with 0xED Ed25519, with 0xF2 a uov
 * validator reference; 21 bytes with 0xF1 is a uov account reference. The 46,593-byte uov key form
 * is not a PublicKey; pq::inlineKeyType reads its type.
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
 * Returns the type of a public key that the rules of a ledger accept for an
 * account.
 *
 * @param slice The bytes of a public key.
 * @param rules The rules of the ledger.
 * @return std::nullopt if the public key does not represent a known type, if
 *         its type signs for no account, or if its type needs an amendment
 *         that `rules` does not enable: a Dilithium key while featureQuantum
 *         is disabled. A uov reference gives std::nullopt under any rules: it
 *         is resolved and verified with the functions of PQPublicKey.h, not as
 *         a PublicKey, each behind its own featureQuantumUOV check.
 */
[[nodiscard]] std::optional<KeyType>
publicKeyType(Slice const& slice, Rules const& rules);

/**
 * Verify a secp256k1 signature on the digest of a message.
 */
[[nodiscard]] bool
verifyDigest(
    PublicKey const& publicKey,
    UInt256 const& digest,
    Slice const& sig,
    bool mustBeFullyCanonical = true) noexcept;

/**
 * Verify a signature on a message.
 * With secp256k1 signatures, the data is first hashed with
 * SHA512-Half, and the resulting digest is signed.
 * A uov reference verifies nothing: pq::verify verifies with the key form
 * the reference resolves to.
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
}  // namespace xrpl

//------------------------------------------------------------------------------

namespace json {
template <>
inline xrpl::PublicKey
getOrThrow(json::Value const& v, xrpl::SField const& field)
{
    using namespace xrpl;
    std::string const b58 = getOrThrow<std::string>(v, field);
    // A key that signs for an account: no caller takes a uov reference.
    if (auto pubKeyBlob = strUnHex(b58); pubKeyBlob.has_value() &&
        isKeyAllowed(makeSlice(*pubKeyBlob), KeyRole::Account, EnabledAlgorithms::compiled()))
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
