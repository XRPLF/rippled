#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyAlgorithm.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

// The byte forms of a public key that is published once and then named by a
// short reference.
//
//   key form:             0xF0 | type (1 byte) | public key
//   account reference:    0xF1 | key id (20 bytes)              21 bytes
//   validator reference:  0xF2 | key hash (32 bytes)            33 bytes
//
// The type byte is the keyFormType of the key's row of kKeyAlgorithms. The
// key id is the RIPEMD-160 of the SHA-256 of the bytes that the keyIdRule of
// the row names. The key hash is the SHA-512-half of the key form. A
// reference verifies no signature: it names the key that does.

namespace xrpl {

/**
 * First byte of the key form.
 */
inline constexpr std::uint8_t kKeyFormPrefix = 0xF0;

/**
 * First byte of an account reference.
 */
inline constexpr std::uint8_t kAccountReferencePrefix = 0xF1;

/**
 * First byte of a validator reference.
 */
inline constexpr std::uint8_t kValidatorReferencePrefix = 0xF2;

/**
 * Size of an account reference: 0xF1 and the 20-byte key id.
 */
inline constexpr std::size_t kAccountReferenceBytes = 1 + AccountID::kBytes;

/**
 * Size of a validator reference: 0xF2 and the 32-byte key hash.
 */
inline constexpr std::size_t kValidatorReferenceBytes = 1 + UInt256::kBytes;

// keyAlgorithmOf() gives no row for a reference or for a key form: no row
// has keys with the size and the first byte of one.
static_assert([] {
    auto const accepts = [](KeyAlgorithm const& row, std::size_t size, std::uint8_t first) {
        return row.publicKeySize == size &&
            (row.headers.empty() || std::ranges::contains(row.headers, first));
    };
    for (auto const& row : kKeyAlgorithms)
    {
        if (accepts(row, kAccountReferenceBytes, kAccountReferencePrefix) ||
            accepts(row, kValidatorReferenceBytes, kValidatorReferencePrefix))
            return false;
        for (auto const& other : kKeyAlgorithms)
        {
            if (other.keyFormType != 0 && accepts(row, 2 + other.publicKeySize, kKeyFormPrefix))
                return false;
        }
    }
    return true;
}());

/**
 * Returns the algorithm whose key forms have a type byte.
 *
 * @param type The type byte of a key form.
 * @return null if `type` is 0 or if no algorithm has that type byte.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithmOfKeyFormType(std::uint8_t type) noexcept;

/**
 * Returns the algorithm of a well-formed key form: 0xF0, the type byte of
 * an algorithm, and a public key with the size of a key of that algorithm
 * and, when the algorithm has header bytes, one of them as its first byte.
 *
 * @param key The bytes to read.
 * @return null if `key` is not a key form.
 */
[[nodiscard]] KeyAlgorithm const*
keyAlgorithmOfKeyForm(Slice const& key) noexcept;

/**
 * Check whether `key` is an account reference: 0xF1 followed by 20 bytes.
 *
 * @param key The bytes to read.
 * @return `true` for an account reference.
 */
[[nodiscard]] bool
isAccountReference(Slice const& key) noexcept;

/**
 * Check whether `key` is a validator reference: 0xF2 followed by 32 bytes.
 *
 * @param key The bytes to read.
 * @return `true` for a validator reference.
 */
[[nodiscard]] bool
isValidatorReference(Slice const& key) noexcept;

/**
 * The key id that an account reference carries.
 *
 * @param ref An account reference: isAccountReference(ref) is `true`. A
 *            release build does not check it.
 * @return The key id.
 */
[[nodiscard]] AccountID
accountReferenceKeyID(Slice const& ref) noexcept;

/**
 * The key hash that a validator reference carries.
 *
 * @param ref A validator reference: isValidatorReference(ref) is `true`. A
 *            release build does not check it.
 * @return The key hash.
 */
[[nodiscard]] UInt256
validatorReferenceKeyHash(Slice const& ref) noexcept;

/**
 * Build the key form of a public key.
 *
 * @param algorithm The algorithm of the key. It has a key form: its
 *                  keyFormType is not 0. A release build does not check it.
 * @param rawKey The bytes of the public key: publicKeySize bytes of
 *               `algorithm`. A release build does not check the size.
 * @return 0xF0, the type byte of `algorithm` and `rawKey`.
 */
[[nodiscard]] Blob
makeKeyForm(KeyAlgorithm const& algorithm, Slice const& rawKey);

/**
 * The key id of a public key.
 *
 * @param algorithm The algorithm of the key. If its keyIdRule is
 *                  KeyIdRule::KeyForm, it has a key form: its keyFormType is
 *                  not 0. A release build does not check it.
 * @param rawKey The bytes of the public key, without the prefix and the type
 *               byte of the key form.
 * @return The RIPEMD-160 of the SHA-256 of `rawKey` for KeyIdRule::RawKey,
 *         and of the key form of `rawKey` for KeyIdRule::KeyForm.
 */
[[nodiscard]] AccountID
calcKeyID(KeyAlgorithm const& algorithm, Slice const& rawKey);

/**
 * Build an account reference.
 *
 * @param id The key id.
 * @return The 21-byte reference.
 */
[[nodiscard]] Blob
makeAccountReference(AccountID const& id);

/**
 * Build the validator reference of a key form.
 *
 * @param keyForm A key form: 0xF0, a type byte and a public key. A release
 *                build does not check it.
 * @return The 33-byte reference: 0xF2 and the SHA-512-half of `keyForm`.
 */
[[nodiscard]] Blob
makeValidatorReference(Slice const& keyForm);

/**
 * The public key bytes of a key form.
 *
 * @param keyForm A key form: 0xF0, a type byte and a public key. A release
 *                build does not check it.
 * @return The bytes after the prefix and the type byte. The slice points
 *         into `keyForm`.
 */
[[nodiscard]] Slice
rawKey(Slice const& keyForm) noexcept;

}  // namespace xrpl
