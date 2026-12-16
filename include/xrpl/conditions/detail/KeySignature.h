#pragma once

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/conditions/Condition.h>
#include <xrpl/conditions/Fulfillment.h>

#include <cstdint>
#include <memory>
#include <system_error>
#include <utility>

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
    deserialize(Slice s, std::error_code& ec);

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
    fingerprint() const override;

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
     *         kKeyAlgorithms that is not a weak Ed25519 key, and the
     *         signature is valid for `data`.
     */
    [[nodiscard]] bool
    validate(Slice data) const override;
};

}  // namespace xrpl::cryptoconditions
