/*
    This file is part of xahaud: https://github.com/Xahau/xahaud
    Copyright (c) 2026 XRPL Labs

    Permission to use, copy, modify, and/or distribute this software for any
    purpose  with  or without fee is hereby granted, provided that the above
    copyright notice and this permission notice appear in all copies.

    THE  SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
    WITH  REGARD  TO  THIS  SOFTWARE  INCLUDING  ALL  IMPLIED  WARRANTIES  OF
    MERCHANTABILITY  AND  FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
    ANY  SPECIAL ,  DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
    WHATSOEVER  RESULTING  FROM  LOSS  OF USE, DATA OR PROFITS, WHETHER IN AN
    ACTION  OF  CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
    OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
//==============================================================================

#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Seed.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xrpl {
class Rules;
}  // namespace xrpl

namespace xrpl::pq {

/**
 * UOV public keys: OV-Ip with compressed public keys (pqov round 3).
 *
 * A UOV public key has 46,591 bytes, too many to carry in every
 * transaction, validation and proposal. It has three byte forms:
 *
 *   key form (inline):    0xF0 | type (1 byte) | public key   46,593 bytes
 *   account reference:    0xF1 | key id (20 bytes)              21 bytes
 *   validator reference:  0xF2 | key hash (32 bytes)            33 bytes
 *
 * The key id is RIPEMD-160 of SHA-256 of the key form: calcAccountID() of
 * the key form, so the type byte is part of what is hashed, and a master-key
 * signer's AccountID is derived from its key as for every other key. The key
 * hash is SHA-512-half of the key form. A reference names the key form that
 * it resolves to; only the key form verifies a signature.
 *
 * Signatures are pqov's raw signature bytes: there is no prefix, the scheme
 * is known from the key.
 */

/**
 * First byte of the key form.
 */
inline constexpr std::uint8_t kInlinePrefix = 0xF0;

/**
 * First byte of an account reference.
 */
inline constexpr std::uint8_t kReferencePrefix = 0xF1;

/**
 * First byte of a validator reference.
 */
inline constexpr std::uint8_t kValidatorReferencePrefix = 0xF2;

/**
 * Scheme and parameter set: the type byte of the key form. Values are never
 * reused: a parameter change is a new type, so existing ledger objects and
 * signatures stay verifiable.
 */
enum class KeyType : std::uint8_t {
    UovIp = 0x01,  ///< UOV OV(256,119,45), compressed public key.
};

/**
 * Size of an account reference: 0xF1 and the 20 byte key id.
 */
inline constexpr std::size_t kReferenceBytes = 1 + AccountID::kBytes;

/**
 * Size of a validator reference: 0xF2 and the 32 byte key hash.
 */
inline constexpr std::size_t kValidatorReferenceBytes = 1 + uint256::kBytes;

/**
 * Size of the secret seed a key pair is made from.
 */
inline constexpr std::size_t kSeedBytes = 32;

/**
 * Size of a UovIp signature.
 */
inline constexpr std::size_t kSignatureBytes = 135;

/**
 * Whether the rules accept UOV keys.
 *
 * Every UOV gate reads this, so a UOV form is a key of unknown type unless
 * QuantumUOV is enabled.
 *
 * @param rules The rules in force.
 * @return true when QuantumUOV is enabled.
 */
[[nodiscard]] bool
isEnabled(Rules const& rules);

/**
 * The key type that `b` names in a key form.
 *
 * @param b The type byte.
 * @return The type, or std::nullopt for an unknown byte.
 */
[[nodiscard]] std::optional<KeyType>
keyTypeFromByte(std::uint8_t b) noexcept;

/**
 * Size of the public key of a type, without the two prefix bytes.
 *
 * @param t The key type.
 * @return 46,591 for UovIp.
 */
[[nodiscard]] std::size_t
publicKeyBytes(KeyType t) noexcept;

/**
 * Size of a signature of a type.
 *
 * @param t The key type.
 * @return 135 for UovIp.
 */
[[nodiscard]] std::size_t
signatureBytes(KeyType t) noexcept;

/**
 * Size of the expanded public key that the verification cache holds.
 *
 * @param t The key type.
 * @return 321,300 for UovIp.
 */
[[nodiscard]] std::size_t
expandedPublicKeyBytes(KeyType t) noexcept;

/**
 * The key type of a well-formed key form: 0xF0, a known type byte, and
 * exactly 2 + publicKeyBytes(type) bytes.
 *
 * @param key The bytes to read.
 * @return The type, or std::nullopt when `key` is not a key form.
 */
[[nodiscard]] std::optional<KeyType>
inlineKeyType(Slice const& key) noexcept;

/**
 * Whether `key` is a well-formed key form.
 *
 * @param key The bytes to read.
 * @return true when inlineKeyType(key) has a value.
 */
[[nodiscard]] inline bool
isInlineKey(Slice const& key) noexcept
{
    return inlineKeyType(key).has_value();
}

/**
 * Whether `key` is an account reference: 0xF1 followed by 20 bytes.
 *
 * @param key The bytes to read.
 * @return true for an account reference.
 */
[[nodiscard]] bool
isKeyReference(Slice const& key) noexcept;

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
 * @param ref An account reference (isKeyReference(ref) is true).
 * @return The key id.
 */
[[nodiscard]] AccountID
referenceAccountID(Slice const& ref) noexcept;

/**
 * The account that a transaction's signing key names: the account of a
 * secp256k1 or ed25519 key, of a dilithium key while Quantum is enabled, or,
 * while QuantumUOV is enabled, the key id of an account reference. Any other key, a validator
 * reference among them, names none. Transaction signature checks and signer resolution both use
 * this rule.
 *
 * @param key The signing key: SigningPubKey of a transaction or of a signer.
 * @param rules The rules of the ledger that the transaction applies to.
 * @return The account, or std::nullopt when `key` names none.
 */
[[nodiscard]] std::optional<AccountID>
signingKeyAccountID(Slice const& key, Rules const& rules);

/**
 * The key id of a key form: RIPEMD-160 of SHA-256 of its bytes.
 *
 * @param inlineKey A key form (isInlineKey(inlineKey) is true).
 * @return The key id, which is the key's AccountID.
 */
[[nodiscard]] AccountID
calcAccountID(Slice const& inlineKey) noexcept;

/**
 * The key hash of a key form: SHA-512-half of its bytes.
 *
 * @param inlineKey A key form (isInlineKey(inlineKey) is true).
 * @return The key hash.
 */
[[nodiscard]] uint256
calcKeyHash(Slice const& inlineKey) noexcept;

/**
 * Build the key form from a type and the public key.
 *
 * @param t The key type.
 * @param rawKey The publicKeyBytes(t) bytes of the public key.
 * @return 0xF0, the type byte and `rawKey`.
 */
[[nodiscard]] Blob
makeInlineKey(KeyType t, Slice const& rawKey);

/**
 * Build an account reference.
 *
 * @param id The key id.
 * @return The 21 byte reference.
 */
[[nodiscard]] Blob
makeReference(AccountID const& id);

/**
 * Build the validator reference of a key form.
 *
 * @param inlineKey A key form (isInlineKey(inlineKey) is true).
 * @return The 33 byte reference: 0xF2 and calcKeyHash(inlineKey).
 */
[[nodiscard]] Blob
makeValidatorReference(Slice const& inlineKey);

/**
 * The public key bytes of a key form.
 *
 * @param inlineKey A key form (isInlineKey(inlineKey) is true).
 * @return The bytes after the prefix and the type byte.
 */
[[nodiscard]] inline Slice
rawKey(Slice const& inlineKey) noexcept
{
    return Slice(inlineKey.data() + 2, inlineKey.size() - 2);
}

/**
 * An expanded public key, shared by the verifications that use it.
 */
using ExpandedKey = std::shared_ptr<std::vector<std::uint8_t> const>;

/**
 * Expand a key form and keep its expansion for verify() while the caller
 * holds the result.
 *
 * The caller holds only a key it took from a verified manifest, such as the
 * manifest cache does for the current key of a trusted validator. The key
 * stays expanded however many other keys are used meanwhile.
 *
 * @param inlineKey The key form.
 * @param known The key's expansion when the caller already has it, such as
 *        verifyExpanded() returned for the manifest; it is used in place of a
 *        new expansion.
 * @return The expanded key, or null when `inlineKey` is not a key form or
 *         cannot be expanded.
 */
[[nodiscard]] ExpandedKey
retainExpandedKey(Slice const& inlineKey, ExpandedKey const& known = {}) noexcept;

/**
 * Expand the key form of a verified manifest that no caller retains, and
 * cache its expansion for verify().
 *
 * The caller passes only a key it took from a manifest whose signatures
 * verified, such as the manifest cache does for an unlisted validator. These
 * keys have their own cache, apart from the keys retainExpandedKey() holds
 * and the account keys: the expansions of the 64 keys used most recently.
 *
 * @param inlineKey The key form.
 * @param known The key's expansion when the caller already has it, as for
 *        retainExpandedKey().
 * @return The expanded key, or null when `inlineKey` is not a key form or
 *         cannot be expanded.
 */
[[nodiscard]] ExpandedKey
cacheManifestKey(Slice const& inlineKey, ExpandedKey const& known = {}) noexcept;

/**
 * Verify `sig` over `msg` with a key form.
 *
 * Uses the expansion that retainExpandedKey() holds for the key, else the one
 * cacheManifestKey() cached, else expands the key for this call only. It
 * caches nothing, so a key from an unverified source, such as a
 * PQKeySignature or a manifest not yet verified, pushes no key out of a
 * cache.
 *
 * @param inlineKey The key form.
 * @param msg The signed message.
 * @param sig The signature.
 * @return true when `inlineKey` is a key form, `sig` has signatureBytes()
 *         bytes and pqov's ov_verify accepts it; false otherwise.
 */
[[nodiscard]] bool
verify(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept;

/**
 * Verify `sig` over `msg` with a key form, as verify() does, and return the
 * expansion it used, so a caller that keeps the key after the check does not
 * expand it again.
 *
 * @param inlineKey The key form.
 * @param msg The signed message.
 * @param sig The signature.
 * @return The expansion, or null when the signature does not verify.
 */
[[nodiscard]] ExpandedKey
verifyExpanded(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept;

/**
 * Verify `sig` over `msg` with the key form of a PQPublicKey ledger entry.
 *
 * Account keys have their own cache, apart from the keys retainExpandedKey()
 * holds: the expansions of the 64 account keys used most recently. A key
 * enters it only when `sig` verifies, so a signature that fails pushes no
 * key out.
 *
 * @param inlineKey The key form, read from a PQPublicKey ledger entry.
 * @param msg The signed message.
 * @param sig The signature.
 * @return As verify().
 */
[[nodiscard]] bool
verifyLedgerKey(Slice const& inlineKey, Slice const& msg, Slice const& sig) noexcept;

/**
 * Whether verify() or verifyLedgerKey() has an expansion of a key form
 * without expanding it again.
 *
 * Each cache matches a key form by all of its bytes.
 *
 * @param inlineKey The key form.
 * @return true when a held key, the manifest key cache or the account key
 *         cache has its expansion.
 */
[[nodiscard]] bool
isExpansionCached(Slice const& inlineKey) noexcept;

/**
 * The number of key expansions this process has made, for tests and
 * diagnostics: a key form expanded once a second is the work an attacker can
 * ask of a server.
 *
 * @return The count since the process started.
 */
[[nodiscard]] std::uint64_t
expansionCount() noexcept;

/**
 * The 32 byte secret seed of a UOV key made from a 16 byte family seed.
 *
 * @param seed The family seed, as wallet_propose and [validation_seed] use.
 * @return SHA-512-half of the seed's 16 bytes. The caller erases it after use.
 */
[[nodiscard]] uint256
seedFromFamilySeed(Seed const& seed);

/**
 * Derive the key form from a 32 byte secret seed.
 *
 * @param t The key type.
 * @param seed The kSeedBytes secret seed.
 * @return The key form, or std::nullopt for a seed of another size.
 */
[[nodiscard]] std::optional<Blob>
publicKeyFromSeed(KeyType t, Slice const& seed);

/**
 * Sign `msg` with the key made from a 32 byte secret seed.
 *
 * The secret key is expanded from the seed for each call; a signer of many
 * messages expands it once with expandSecretKey(). UOV signatures carry a
 * random salt, so two signatures of one message differ.
 *
 * @param t The key type.
 * @param seed The kSeedBytes secret seed.
 * @param msg The message.
 * @return The signature, or std::nullopt for a seed of another size.
 */
[[nodiscard]] std::optional<Blob>
sign(KeyType t, Slice const& seed, Slice const& msg);

/**
 * A UOV secret key expanded from its 32 byte seed: 278,087 bytes for
 * UovIp. Its bytes are erased when it is destroyed.
 */
class ExpandedSecretKey;

/**
 * Expand the secret key of a 32 byte seed once, for a signer that signs
 * many messages with it, such as a validator.
 *
 * @param t The key type.
 * @param seed The kSeedBytes secret seed.
 * @return The expanded key, or null for a seed of another size.
 */
[[nodiscard]] std::shared_ptr<ExpandedSecretKey const>
expandSecretKey(KeyType t, Slice const& seed);

/**
 * Sign `msg` with an expanded secret key, which sign() would expand again
 * for each call.
 *
 * @param sk The expanded secret key.
 * @param msg The message.
 * @return The signature, or std::nullopt when pqov fails.
 */
[[nodiscard]] std::optional<Blob>
sign(ExpandedSecretKey const& sk, Slice const& msg);

/**
 * Name of the pqov implementation this process uses: "avx2", "neon" or
 * "portable". It is chosen at the first use, from what the CPU supports.
 *
 * @return The name.
 */
[[nodiscard]] char const*
implementationName() noexcept;

}  // namespace xrpl::pq
