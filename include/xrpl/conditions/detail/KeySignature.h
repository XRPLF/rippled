#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/conditions/Condition.h>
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

/**
 * A fulfillment that holds a public key and a signature of that key.
 *
 * The condition holds a hash of the key and names no algorithm. The size and
 * the first byte of the key select a row of kKeyAlgorithms, and that row
 * verifies the signature. An algorithm that is added to the table is
 * therefore a key of this type with no change here.
 */
class KeySignature final : public Fulfillment
{
private:
    Buffer publicKey_;
    Buffer signature_;

public:
    /**
     * Parse the payload of a KeySignature fulfillment.
     *
     * The payload is two octet strings: the public key with tag 0, then the
     * signature with tag 1. The parser does not check that the key is a key
     * of an algorithm: validate() does.
     *
     * @param s A slice containing the DER encoded payload
     * @param ec indicates success or failure of the operation
     * @return the fulfillment, if successful; empty pointer otherwise.
     */
    static std::unique_ptr<Fulfillment>
    deserialize(Slice s, std::error_code& ec)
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

    /**
     * Make a fulfillment from the bytes of a key and of a signature.
     *
     * @param publicKey The bytes of the public key. They need not be a key
     *        of an algorithm: validate() then returns `false`.
     * @param signature The bytes of the signature.
     */
    KeySignature(Buffer&& publicKey, Buffer&& signature) noexcept
        : publicKey_(std::move(publicKey)), signature_(std::move(signature))
    {
    }

    /**
     * The bytes of the public key, as the fulfillment holds them.
     *
     * @return A view of the bytes. It is valid while this object exists.
     */
    [[nodiscard]] Slice
    publicKey() const noexcept
    {
        return publicKey_;
    }

    [[nodiscard]] Type
    type() const override
    {
        return Type::KeySignature;
    }

    /**
     * The SHA-256 hash of the DER sequence that holds the public key as an
     * octet string with tag 0.
     *
     * @return The 32 bytes of the hash.
     */
    [[nodiscard]] Buffer
    fingerprint() const override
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

    /**
     * The size of the public key in bytes.
     *
     * The cost comes from the fulfillment alone and not from the row of the
     * algorithm, so a condition that a ledger holds still matches when a row
     * of the table changes.
     *
     * @return The size of the public key.
     */
    [[nodiscard]] std::uint32_t
    cost() const override
    {
        return static_cast<std::uint32_t>(publicKey_.size());
    }

    [[nodiscard]] Condition
    condition() const override
    {
        return {type(), cost(), fingerprint()};
    }

    /**
     * Check that the signature is a signature of a message by the key.
     *
     * The result does not depend on the rules of a ledger: the caller checks
     * that the ledger has the algorithm of the key.
     *
     * @param data The message.
     * @return `true` if the bytes of the key are a key of an algorithm of
     *         kKeyAlgorithms that is not a weak Ed25519 key, the signature is
     *         not larger than the largest of that algorithm, and the
     *         signature is valid for `data`.
     */
    [[nodiscard]] bool
    validate(Slice data) const override
    {
        Slice const key = publicKey_;

        // A PublicKey stops the program for bytes that are a key of no
        // algorithm, so find the algorithm first.
        auto const* const algorithm = keyAlgorithmOf(key);
        if (algorithm == nullptr)
            return false;

        if (signature_.size() > algorithm->maxSignatureSize)
            return false;

        if (isWeakEd25519Key(key))
            return false;

        return verify(PublicKey{key}, data, signature_);
    }

private:
    // The identifier octet and the DER length octets that start a value of
    // `length` bytes.
    static std::vector<std::uint8_t>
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

    // Reads one field of the payload: a primitive, context-specific octet
    // string with the tag `tag`. Moves `s` past the field.
    static Buffer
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

        // parseOctetString() takes a 32-bit count, so refuse here a length
        // that the rest of the payload cannot hold.
        if (p.length > s.size())
        {
            ec = Error::BufferUnderfull;
            return {};
        }

        return parseOctetString(s, static_cast<std::uint32_t>(p.length), ec);
    }
};

}  // namespace xrpl::cryptoconditions
