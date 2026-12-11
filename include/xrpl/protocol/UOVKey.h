#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Seed.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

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
 * The key id is RIPEMD-160 of SHA-256 of the key form: calcKeyID() of
 * the key form, so the type byte is part of what is hashed, and a master-key
 * signer's AccountID is derived from its key as for every other key. The key
 * hash is SHA-512-half of the key form. A reference names the key form that
 * it resolves to; only the key form verifies a signature.
 *
 * Signatures are pqov's raw signature bytes: there is no prefix, the scheme
 * is known from the key.
 */
namespace xrpl::uov {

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
 * Scheme and parameter set: the type byte of the key form. Values are never
 * reused: a parameter change is a new type, so existing ledger objects and
 * signatures stay verifiable.
 */
enum class ParameterSet : std::uint8_t {
    UovIp = 0x01,  ///< UOV OV(256,119,45), compressed public key.
};

/**
 * Size of an account reference: 0xF1 and the 20 byte key id.
 */
inline constexpr std::size_t kAccountReferenceBytes = 1 + AccountID::kBytes;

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
 * The key type that `b` names in a key form.
 *
 * @param b The type byte.
 * @return The type, or std::nullopt for an unknown byte.
 */
[[nodiscard]] std::optional<ParameterSet>
parameterSetFromByte(std::uint8_t b) noexcept;

/**
 * Size of the public key of a type, without the two prefix bytes.
 *
 * @param t The key type.
 * @return 46,591 for UovIp.
 */
[[nodiscard]] std::size_t
publicKeyBytes(ParameterSet t) noexcept;

/**
 * Size of a signature of a type.
 *
 * @param t The key type.
 * @return 135 for UovIp.
 */
[[nodiscard]] std::size_t
signatureBytes(ParameterSet t) noexcept;

/**
 * The key type of a well-formed key form: 0xF0, a known type byte, and
 * exactly 2 + publicKeyBytes(type) bytes.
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
 * The key hash that a validator reference carries.
 *
 * @param ref A validator reference (isValidatorReference(ref) is true).
 * @return The key hash.
 */
[[nodiscard]] uint256
validatorReferenceKeyHash(Slice const& ref) noexcept;

/**
 * The key id of a key form: RIPEMD-160 of SHA-256 of its bytes.
 *
 * @param keyForm A key form (isKeyForm(keyForm) is true).
 * @return The key id, which is the key's AccountID.
 */
[[nodiscard]] AccountID
calcKeyID(Slice const& keyForm) noexcept;

/**
 * The key id of the key form that a type and a public key make, with no copy
 * of the key.
 *
 * @param type The key type.
 * @param rawKey The bytes of the public key.
 * @return calcKeyID(makeKeyForm(type, rawKey)).
 */
[[nodiscard]] AccountID
calcKeyID(ParameterSet type, Slice const& rawKey) noexcept;

/**
 * The key hash of a key form: SHA-512-half of its bytes.
 *
 * @param keyForm A key form (isKeyForm(keyForm) is true).
 * @return The key hash.
 */
[[nodiscard]] uint256
calcKeyHash(Slice const& keyForm) noexcept;

/**
 * Build the key form from a type and the public key.
 *
 * @param t The key type.
 * @param rawKey The publicKeyBytes(t) bytes of the public key.
 * @return 0xF0, the type byte and `rawKey`.
 */
[[nodiscard]] Blob
makeKeyForm(ParameterSet t, Slice const& rawKey);

/**
 * Build an account reference.
 *
 * @param id The key id.
 * @return The 21 byte reference.
 */
[[nodiscard]] Blob
makeAccountReference(AccountID const& id);

/**
 * Build the validator reference of a key form.
 *
 * @param keyForm A key form (isKeyForm(keyForm) is true).
 * @return The 33 byte reference: 0xF2 and calcKeyHash(keyForm).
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

/**
 * An expanded public key, shared by the verifications that use it.
 */
using ExpandedKey = std::shared_ptr<std::vector<std::uint8_t> const>;

/**
 * The bytes of a key form inside a buffer that the pointer keeps alive.
 */
using SharedKeyForm = std::shared_ptr<Slice const>;

/**
 * What a signature check found.
 */
enum class Verdict : std::uint8_t {
    /**
     * The signature is a signature of the message by the key.
     */
    Valid,
    /**
     * The signature is not one, or the key or the signature is malformed.
     */
    Invalid,
    /**
     * The server could not check the signature, because an allocation
     * failed. It says nothing about the signature.
     */
    Unchecked,
};

/**
 * Keep the expansion of a key form for verifyExpanded() and
 * verifyManifestKey() while the caller holds the result.
 *
 * The caller holds only a key it took from a verified manifest, such as the
 * manifest cache does for the signing key of each manifest it holds. The key
 * stays expanded however many other keys are used meanwhile. A key has one
 * expansion: callers that retain one key at the same time, from any thread,
 * get the same object.
 *
 * @param keyForm The key form.
 * @param known The expansion of `keyForm`, such as verifyExpanded() returned
 *        for the manifest; it is held when no expansion is held for the key.
 * @return The expansion held for the key, or null when `keyForm` is not a
 *         key form.
 *
 * @par Thread Safety
 *
 * May be called concurrently.
 */
[[nodiscard]] ExpandedKey
retainExpandedKey(Slice const& keyForm, ExpandedKey const& known) noexcept;

/**
 * Verify `sig` over `msg` with a key form from a source that is not yet
 * verified, such as a KeySignature.
 *
 * It reads no cache and caches nothing: the key is expanded for this call,
 * so it pushes no key out of a cache.
 *
 * @param keyForm The key form.
 * @param msg The signed message.
 * @param sig The signature.
 * @return Valid when `keyForm` is a key form, `sig` has signatureBytes()
 *         bytes and pqov's ov_verify accepts it; Unchecked when the key
 *         could not be expanded; Invalid otherwise.
 */
[[nodiscard]] Verdict
verify(Slice const& keyForm, Slice const& msg, Slice const& sig) noexcept;

/**
 * The result of verifyExpanded().
 */
struct Verification
{
    Verdict verdict = Verdict::Invalid;

    /**
     * The expansion the check used; set only for Verdict::Valid. It is the
     * object retainExpandedKey() holds when it holds one for the key, else a
     * new object.
     */
    ExpandedKey expanded;
};

/**
 * Verify `sig` over `msg` with a key of a manifest that is not yet verified,
 * and return the expansion the check used, so a caller that keeps the key
 * after the check does not expand it again.
 *
 * Uses the expansion that retainExpandedKey() holds for `keyHash`, else
 * expands the key for this call only. It caches nothing.
 *
 * @param keyHash The key hash of the key that the caller knows the signer by.
 * @param keyForm The key form.
 * @param msg The signed message.
 * @param sig The signature.
 * @return The verdict, as verify(), and the expansion; Invalid also when
 *         `keyForm` is not the key that `keyHash` names.
 *
 * @par Thread Safety
 *
 * May be called concurrently.
 */
[[nodiscard]] Verification
verifyExpanded(
    uint256 const& keyHash,
    Slice const& keyForm,
    Slice const& msg,
    Slice const& sig) noexcept;

/**
 * Verify `sig` over `msg` with a key form that the caller took from a
 * verified manifest and knows by a validator reference.
 *
 * Uses the expansion that retainExpandedKey() holds for `keyHash`. When none
 * is held, `keyForm` is checked against `keyHash` and expanded for this
 * call only. It caches nothing.
 *
 * @param keyHash The key hash of the validator reference.
 * @param keyForm The key form.
 * @param msg The signed message.
 * @param sig The signature.
 * @return As verify(); Invalid also when no expansion is held for `keyHash`
 *         and `keyForm` is not the key that `keyHash` names.
 *
 * @par Thread Safety
 *
 * May be called concurrently.
 */
[[nodiscard]] Verdict
verifyManifestKey(
    uint256 const& keyHash,
    Slice const& keyForm,
    Slice const& msg,
    Slice const& sig) noexcept;

/**
 * The key of a PublishedKey ledger entry. The bytes belong to the entry.
 */
struct LedgerKey
{
    ParameterSet type;
    Slice rawKey;
};

/**
 * Verify `sig` over `msg` with the key of the PublishedKey ledger entry of
 * `keyID`.
 *
 * Account keys have their own cache, apart from the keys retainExpandedKey()
 * holds: the expansions of the 64 account keys used most recently, by key
 * id. A key enters it only when it is the key that `keyID` names and `sig`
 * verifies, so a signature that fails pushes no key out. Threads that verify
 * with one uncached key at the same time expand it once.
 *
 * @param keyID The key id that the signer's account reference names.
 * @param msg The signed message.
 * @param sig The signature.
 * @param readKey Reads the key of the entry of `keyID`, or gives
 *        std::nullopt when there is no entry to read. It is called only when
 *        no expansion is cached for `keyID`, and what it throws leaves this
 *        function.
 * @return std::nullopt when no expansion is cached and `readKey` gives no
 *         key. Else Valid when the signature verifies; Unchecked when the
 *         key could not be expanded; Invalid otherwise, also for a key that
 *         `keyID` does not name.
 *
 * @par Thread Safety
 *
 * May be called concurrently; `readKey` runs on the calling thread.
 */
[[nodiscard]] std::optional<Verdict>
verifyLedgerKey(
    AccountID const& keyID,
    Slice const& msg,
    Slice const& sig,
    std::function<std::optional<LedgerKey>()> const& readKey);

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
publicKeyFromSeed(ParameterSet t, Slice const& seed);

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
sign(ParameterSet t, Slice const& seed, Slice const& msg);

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
expandSecretKey(ParameterSet t, Slice const& seed);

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

// For tests.
namespace detail {

/**
 * Whether retainExpandedKey() or verifyLedgerKey() holds an expansion of a
 * key form.
 *
 * @param keyForm The key form.
 * @return true when a held key or the account key cache has its expansion.
 */
[[nodiscard]] bool
isExpansionCached(Slice const& keyForm) noexcept;

/**
 * The number of key expansions this process has made, for tests: a key form
 * expanded once a second is the work an attacker can ask of a server.
 *
 * @return The count since the process started.
 */
[[nodiscard]] std::uint64_t
expansionCount() noexcept;

/**
 * Name of the pqov implementation this process uses: "avx2", "neon" or
 * "portable". It is chosen at the first use, from what the CPU supports.
 *
 * @return The name.
 */
[[nodiscard]] char const*
implementationName() noexcept;

}  // namespace detail

}  // namespace xrpl::uov
