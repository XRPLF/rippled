#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace xrpl {
class Rules;
}  // namespace xrpl

/**
 * The byte forms of a post-quantum public key that is published once in a
 * PQPublicKey ledger entry and then named by a short reference.
 *
 *   key form:             0xF0 | type (1 byte) | public key
 *   account reference:    0xF1 | key id (20 bytes)              21 bytes
 *   validator reference:  0xF2 | key hash (32 bytes)            33 bytes
 *
 * For an ML-DSA-44 key the key form has 2 + PublicKey::kDilithiumSize bytes,
 * the key id is calcAccountID() of the raw public key, which is the AccountID
 * of an account whose master key is that key, and the key hash is
 * SHA-512-half of the key form. A reference verifies no signature: it names
 * the key that does.
 */
namespace xrpl::pq {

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
 * Scheme and parameter set: the type byte of the key form and of a
 * PQPublicKey entry. Values are never reused; 0x01 belongs to UOV.
 */
enum class ParameterSet : std::uint8_t {
    MlDsa44 = 0x02,  ///< ML-DSA-44 (Dilithium), a PublicKey::kDilithiumSize-byte key.
};

/**
 * Size of an account reference: 0xF1 and the 20-byte key id.
 */
inline constexpr std::size_t kAccountReferenceBytes = 1 + AccountID::kBytes;

/**
 * Size of a validator reference: 0xF2 and the 32-byte key hash.
 */
inline constexpr std::size_t kValidatorReferenceBytes = 1 + uint256::kBytes;

/**
 * Whether the rules accept a key published in a PQPublicKey entry and its
 * account reference.
 *
 * @param rules The rules in force.
 * @return true when featureQuantum is enabled.
 */
[[nodiscard]] bool
isEnabled(Rules const& rules);

/**
 * The key type of a well-formed key form: 0xF0, a known type byte, and the
 * size of a key of that type after the two prefix bytes.
 *
 * @param key The bytes to read.
 * @return The type, or std::nullopt when `key` is not a key form.
 */
[[nodiscard]] std::optional<ParameterSet>
keyFormParameterSet(Slice const& key) noexcept;

/**
 * Whether `key` is a well-formed key form.
 *
 * @param key The bytes to read.
 * @return true when keyFormParameterSet(key) has a value.
 */
[[nodiscard]] inline bool
isKeyForm(Slice const& key) noexcept
{
    return keyFormParameterSet(key).has_value();
}

/**
 * Whether `key` is an account reference: 0xF1 followed by 20 bytes.
 *
 * @param key The bytes to read.
 * @return true for an account reference.
 */
[[nodiscard]] bool
isAccountReference(Slice const& key) noexcept;

/**
 * Whether `key` is a validator reference: 0xF2 followed by 32 bytes.
 *
 * @param key The bytes to read.
 * @return true for a validator reference.
 */
[[nodiscard]] bool
isValidatorReference(Slice const& key) noexcept;

/**
 * The key id that an account reference carries.
 *
 * @param ref An account reference (isAccountReference(ref) is true).
 * @return The key id.
 */
[[nodiscard]] AccountID
accountReferenceKeyID(Slice const& ref) noexcept;

/**
 * Whether a key may sign a transaction under the rules of a ledger: a key
 * that publicKeyType(key, rules) accepts, or, while featureQuantum is
 * enabled, an account reference.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return true when signingKeyAccountID(key, rules) names an account.
 */
[[nodiscard]] bool
isSigningKey(Slice const& key, Rules const& rules);

/**
 * The account that a transaction's signing key names: calcAccountID() of a
 * key that publicKeyType(key, rules) accepts, or, while featureQuantum is
 * enabled, the key id of an account reference. Any other key, a validator
 * reference among them, names none.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return The account, or std::nullopt when `key` names none.
 */
[[nodiscard]] std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules);

/**
 * The key id of a public key of a type.
 *
 * @param type The key type.
 * @param rawKey The bytes of the public key, without the key form's prefix.
 * @return For MlDsa44, RIPEMD-160 of SHA-256 of `rawKey`.
 */
[[nodiscard]] AccountID
calcKeyID(ParameterSet type, Slice const& rawKey) noexcept;

/**
 * Build the key form from a type and the public key.
 *
 * @param type The key type.
 * @param rawKey The bytes of the public key.
 * @return 0xF0, the type byte and `rawKey`.
 */
[[nodiscard]] Blob
makeKeyForm(ParameterSet type, Slice const& rawKey);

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
 * @param keyForm A key form (isKeyForm(keyForm) is true).
 * @return The 33-byte reference: 0xF2 and SHA-512-half of `keyForm`.
 */
[[nodiscard]] Blob
makeValidatorReference(Slice const& keyForm);

/**
 * The public key bytes of a key form.
 *
 * @param keyForm A key form (isKeyForm(keyForm) is true).
 * @return The bytes after the prefix and the type byte.
 */
[[nodiscard]] inline Slice
rawKey(Slice const& keyForm) noexcept
{
    return Slice(keyForm.data() + 2, keyForm.size() - 2);
}

}  // namespace xrpl::pq
