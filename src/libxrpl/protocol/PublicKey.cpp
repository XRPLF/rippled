#include <xrpl/protocol/PublicKey.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/KeyForm.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/detail/KeyBytes.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>

namespace xrpl {

std::ostream&
operator<<(std::ostream& os, PublicKey const& pk)
{
    os << strHex(pk);
    return os;
}

template <>
std::optional<PublicKey>
parseBase58(TokenType type, std::string const& s)
{
    auto const result = decodeBase58Token(s, type);
    auto const pks = makeSlice(result);
    // A reference to a key in the ledger has no Base58 form.
    if (!publicKeyType(pks))
        return std::nullopt;
    return PublicKey(pks);
}

//------------------------------------------------------------------------------

namespace detail {

KeyBytes::KeyBytes(Slice const& bytes) : size_(bytes.size())
{
    if (size_ <= kInlineSize)
    {
        // The data pointer of an empty slice can be null.
        if (!bytes.empty())
            std::memcpy(inline_, bytes.data(), size_);
        return;
    }

    auto heap = std::make_shared_for_overwrite<std::uint8_t[]>(size_);
    std::memcpy(heap.get(), bytes.data(), size_);
    heap_ = std::move(heap);
}

}  // namespace detail

// Refuse a slice that is not a public key or a reference before its bytes are copied.
static Slice
checkedPublicKey(Slice const& slice)
{
    // A reference is shorter than the smallest key or has no row, so it is tested first.
    if (isAccountReference(slice) || isValidatorReference(slice))
        return slice;

    if (slice.size() < minPublicKeySize())
    {
        logicError(
            "PublicKey::PublicKey - Input slice cannot be an undersized "
            "buffer");
    }

    if (keyAlgorithmOf(slice) == nullptr)
        logicError("PublicKey::PublicKey invalid type");
    return slice;
}

PublicKey::PublicKey(Slice const& slice) : bytes_(checkedPublicKey(slice))
{
}

//------------------------------------------------------------------------------

// Returns true iff the Ed25519 key encoding is one of the known invalid
// encodings rejected under the fixCleanup3_5_0 amendment.
// Returns false for non-Ed25519 keys (wrong prefix or size).
bool
isWeakEd25519Key(Slice const keyData)
{
    if (keyData.size() != 33 || keyData[0] != 0xED)
        return false;

    // Check against the known invalid point encodings.
    for (auto const& point : kEd25519SmallOrderPoints)
    {
        if (std::memcmp(keyData.data(), point.data(), 33) == 0)
            return true;
    }

    // Reject y-coordinates that are not fully reduced (y >= p = 2^255 - 19).
    auto const* keyBytes = keyData.data() + 1;
    // p = 2^255 - 19, big-endian (same convention as Order in
    // ed25519Canonical above).
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr std::array<std::uint8_t, 32> P = {
        0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xed,
    };
    // Byte-reverse y to big-endian and clear the x-sign bit.
    std::array<std::uint8_t, 32> y{};  // NOLINT(readability-identifier-naming)
    std::reverse_copy(keyBytes, keyBytes + 32, y.begin());
    y[0] &= 0x7f;
    // true if y >= p (i.e. NOT strictly less than p).
    return !std::ranges::lexicographical_compare(y, P);
}

std::optional<KeyType>
publicKeyType(Slice const& slice)
{
    if (auto const* const algorithm =
            keyAlgorithmFor(slice, KeyRole::Account, EnabledAlgorithms::compiled()))
        return algorithm->type;

    return std::nullopt;
}

std::optional<KeyType>
publicKeyType(Slice const& slice, Rules const& rules)
{
    if (auto const* const algorithm = keyAlgorithmFor(slice, KeyRole::Account, rules))
        return algorithm->type;

    return std::nullopt;
}

bool
verifyDigest(
    PublicKey const& publicKey,
    UInt256 const& digest,
    Slice const& sig,
    bool mustBeFullyCanonical) noexcept
{
    auto const* const algorithm = keyAlgorithmOf(publicKey);
    if (algorithm == nullptr || algorithm->operations->verifyDigest == nullptr)
        return false;

    return algorithm->operations->verifyDigest(publicKey, digest, sig, mustBeFullyCanonical);
}

bool
verify(PublicKey const& publicKey, Slice const& m, Slice const& sig) noexcept
{
    auto const* const algorithm = keyAlgorithmOf(publicKey);
    if (algorithm == nullptr || algorithm->operations->verifyMessage == nullptr)
        return false;

    return algorithm->operations->verifyMessage(publicKey, m, sig);
}

NodeID
calcNodeID(PublicKey const& pk)
{
    static_assert(NodeID::kBytes == sizeof(RipeshaHasher::result_type));

    RipeshaHasher h;
    h(pk.data(), pk.size());
    return NodeID::fromRaw(static_cast<RipeshaHasher::result_type>(h));
}

std::optional<PublicKey>
validatorReference(PublicKey const& signingKey)
{
    auto const* const algorithm = keyAlgorithmOf(signingKey);
    if (algorithm == nullptr || algorithm->keyFormType == 0)
        return std::nullopt;

    auto const reference =
        makeValidatorReference(makeSlice(makeKeyForm(*algorithm, signingKey.slice())));
    return PublicKey{makeSlice(reference)};
}

}  // namespace xrpl
