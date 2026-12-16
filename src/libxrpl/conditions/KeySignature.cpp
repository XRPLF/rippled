#include <xrpl/conditions/detail/KeySignature.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/conditions/Fulfillment.h>
#include <xrpl/conditions/detail/error.h>
#include <xrpl/conditions/detail/utils.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/digest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl::cryptoconditions {

namespace {

// The identifier octet and the DER length octets that start a value of
// `length` bytes.
[[nodiscard]] std::vector<std::uint8_t>
derHeader(std::uint8_t identifier, std::size_t length)
{
    std::vector<std::uint8_t> header{identifier};
    if (length < 0x80)
    {
        header.push_back(static_cast<std::uint8_t>(length));
        return header;
    }

    std::size_t count = 0;
    for (auto rest = length; rest != 0; rest >>= 8)
        ++count;
    header.push_back(static_cast<std::uint8_t>(0x80 | count));
    while (count-- != 0)
        header.push_back(static_cast<std::uint8_t>(length >> (8 * count)));
    return header;
}

// Reads one field of the payload: a primitive, context-specific octet string
// with the tag `tag`. Moves `s` past the field.
[[nodiscard]] Buffer
parseField(Slice& s, std::size_t tag, std::error_code& ec)
{
    using namespace der;

    auto const p = parsePreamble(s, ec);
    if (ec)
        return {};

    if (!isPrimitive(p) || !isContextSpecific(p))
    {
        ec = Error::IncorrectEncoding;
        return {};
    }

    if (p.tag != tag)
    {
        ec = Error::UnexpectedTag;
        return {};
    }

    // parseOctetString() takes a 32-bit count, so refuse here a length that
    // the rest of the payload cannot hold.
    if (p.length > s.size())
    {
        ec = Error::BufferUnderfull;
        return {};
    }

    return parseOctetString(s, static_cast<std::uint32_t>(p.length), ec);
}

}  // namespace

std::unique_ptr<Fulfillment>
KeySignature::deserialize(Slice s, std::error_code& ec)
{
    auto publicKey = parseField(s, 0, ec);
    if (ec)
        return nullptr;

    auto signature = parseField(s, 1, ec);
    if (ec)
        return nullptr;

    if (!s.empty())
    {
        ec = Error::TrailingGarbage;
        return nullptr;
    }

    return std::make_unique<KeySignature>(std::move(publicKey), std::move(signature));
}

Buffer
KeySignature::fingerprint() const
{
    auto const field = derHeader(0x80, publicKey_.size());
    auto const sequence = derHeader(0x30, field.size() + publicKey_.size());

    Sha256Hasher h;
    h(sequence.data(), sequence.size());
    h(field.data(), field.size());
    h(publicKey_.data(), publicKey_.size());
    auto const d = static_cast<Sha256Hasher::result_type>(h);
    return {d.data(), d.size()};
}

bool
KeySignature::validate(Slice data) const
{
    Slice const key = publicKey_;

    // A PublicKey stops the program for bytes that are a key of no algorithm,
    // so find the algorithm first.
    if (keyAlgorithmOf(key) == nullptr)
        return false;

    if (isWeakEd25519Key(key))
        return false;

    return verify(PublicKey{key}, data, signature_);
}

}  // namespace xrpl::cryptoconditions
