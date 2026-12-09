#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/server/Manifest.h>

#include <tools/validator-keys/OwnerOnlyFile.h>
#include <tools/validator-keys/ShrincsState.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace xrpl {

/**
 * The tree of a SHRINCS master key: unbalanced, depth 31, so 32 stateful
 * signatures, each with a counter from the counter directory.
 */
constexpr tools::ShrincsStructure kShrincsMasterStructure{0x00, 0x1F};

/**
 * Generates the secret key of a SHRINCS validator master key. Its SHRINCS
 * seed is the first 48 bytes of SHA-512 of the ASCII role tag
 * "XRPL SHRINCS validator master" and the 16 seed bytes, and its tree is
 * kShrincsMasterStructure.
 *
 * @param seed The seed
 * @return The 82-byte secret key
 */
[[nodiscard]] SecretKey
shrincsMasterSecretKey(Seed const& seed);

/**
 * Returns the SHRINCS public key of an XRPL SHRINCS key: the key without its
 * header byte, which names the key's counter file.
 *
 * @param key A SHRINCS public key
 * @return The 48 bytes
 *
 * @throws std::invalid_argument if @p key is not a SHRINCS key
 */
[[nodiscard]] tools::ShrincsKey
shrincsKeyOf(PublicKey const& key);

/**
 * Returns the token as the base64 JSON object written to [validator_token]. A
 * SHRINCS token holds the 48-byte SHRINCS seed of its signing key, the first
 * 48 bytes of the secret key, from which xrpld generates the key again.
 */
std::string
tokenToBase64(ValidatorToken const& token);

/**
 * The public key of a secret of @p type. A PublicKey holds a uov key as its
 * 33 byte validator reference.
 *
 * @throws std::runtime_error if a uov secret is not a 32 byte seed
 */
PublicKey
publicKeyOf(KeyType type, SecretKey const& secret);

/**
 * The 46,593 byte key form of the uov key a 32 byte seed makes.
 *
 * @throws std::runtime_error if @p seed is not 32 bytes
 */
Blob
uovKeyForm(SecretKey const& seed);

/**
 * Signs @p data with a secret of @p type; a uov secret is its 32 byte seed.
 */
Blob
signAs(KeyType type, SecretKey const& secret, Slice const& data);

/**
 * Whether @p sig over @p data verifies under @p m's signing key; a uov
 * signing key verifies with the key form the manifest holds.
 */
bool
verifyBySigningKey(Manifest const& m, Slice const& data, Slice const& sig);

/**
 * A key as this tool prints and stores it: base58 (`n...`), or for a uov key
 * its 33 byte validator reference in hex, since a uov key has no base58 form.
 */
std::string
keyText(PublicKey const& key);

/**
 * Whether two secret keys hold the same bytes. SecretKey deletes its
 * comparison operators so secrets are compared only where it is deliberate.
 */
bool
sameSecret(SecretKey const& a, SecretKey const& b);

/**
 * The master key of a validator or a validator-list publisher, as stored in
 * the key file, with the manifests, tokens and revocations the master key
 * signs.
 *
 * A manifest is made in two steps so the master signature can come from a
 * signer outside this process: `startToken` fixes the manifest's contents and
 * returns the bytes to sign, `finishToken` takes the signature back. When the
 * master secret is in the key file, `createToken` does both. A revocation
 * follows the same two steps.
 *
 * The secret key is optional. When it is absent the key file was created with
 * `create_external` and the master key never signs inside this process.
 */
class SigningKeys
{
private:
    struct Keys
    {
        // A uov master key is held as its validator reference.
        PublicKey publicKey;
        // Unset when the master key is held by an external signer.
        std::optional<SecretKey> secretKey;
        // The key form of a uov master key, which its manifests carry.
        std::optional<Blob> keyForm;

        Keys() = delete;
        Keys(KeyType type, SecretKey const& secret);
        Keys(PublicKey const& pub) : publicKey(pub), secretKey(std::nullopt)
        {
        }
    };

    // A signing key generated here, kept until its token is finished.
    struct GeneratedKey
    {
        KeyType keyType;
        SecretKey secretKey;
    };

    // A token started and not yet finished: its signing key and, unless an
    // external signer holds that key, the key generated here.
    struct Pending
    {
        PublicKey signingKey;
        std::optional<GeneratedKey> generated;
    };

    KeyType const keyType_;
    Keys const keys_;
    std::vector<std::uint8_t> manifest_;
    std::uint32_t tokenSequence_;
    bool revoked_;
    std::string domain_;
    std::optional<Pending> pending_;
    // Signing keys of the manifests before the stored one; none is used again.
    std::vector<PublicKey> previousSigningKeys_;
    // Where a SHRINCS master key takes its counters; unset, it signs stateless.
    std::optional<std::filesystem::path> shrincsState_;
    // Where the path of each SHRINCS master signature is noted.
    std::ostream* shrincsNotes_ = nullptr;

public:
    /**
     * The result of finishing a token: the manifest and, when the signing key
     * was generated here, its secret.
     */
    struct Finished
    {
        std::string manifest;
        std::optional<SecretKey> secret;
    };

    explicit SigningKeys(KeyType const& keyType);

    SigningKeys(
        KeyType const& keyType,
        SecretKey const& secretKey,
        std::uint32_t tokenSequence,
        bool revoked = false);

    /**
     * Creates keys whose secret is held by an external signer.
     *
     * The key file is written with `"secret_key": "external"`.
     */
    SigningKeys(
        KeyType const& keyType,
        PublicKey const& publicKey,
        std::uint32_t tokenSequence = 0,
        bool revoked = false);

    /**
     * Returns SigningKeys constructed from a JSON key file.
     *
     * @param keyFile Path to JSON key file
     *
     * @throws std::runtime_error if file content is invalid or the stored
     *         manifest is not a valid manifest for this key
     */
    static SigningKeys
    makeSigningKeys(std::filesystem::path const& keyFile);

    /**
     * Sets where a SHRINCS master key takes the counters of its stateful
     * signatures, and where the path of each signature is noted. Without a
     * directory, or when its counter file cannot be trusted, the master key
     * signs on the stateless path. Other key types ignore it.
     *
     * @param dir The counter directory, or nothing for none
     * @param notes Where each signature's path is noted
     */
    void
    useShrincsState(std::optional<std::filesystem::path> dir, std::ostream& notes);

    ~SigningKeys() = default;
    SigningKeys(SigningKeys const&) = default;
    SigningKeys&
    operator=(SigningKeys const&) = delete;

    bool
    operator==(SigningKeys const& rhs) const;

    /**
     * Writes the keys to a JSON key file readable by its owner only. The file
     * is replaced whole, so a failed write leaves the previous content.
     *
     * @param keyFile Path to file to write
     * @param existing `Refuse` to create a new key file only
     *
     * @throws std::runtime_error if the file cannot be written, or with
     *         `Existing::Refuse` it exists
     */
    void
    writeToFile(
        std::filesystem::path const& keyFile,
        OwnerOnlyFile::Existing existing = OwnerOnlyFile::Existing::Replace) const;

    /**
     * Starts a token: fixes the next manifest's contents and returns the
     * bytes both its signatures cover, as hex.
     *
     * With @p externalSigningKey the token delegates to that key and its
     * signature must come from outside too; otherwise a signing key of
     * @p keyType is generated and kept pending until `finishToken`.
     *
     * While a token is pending, the same call returns the pending token's
     * bytes again, so a lost signature can be made over the same bytes.
     *
     * @throws std::runtime_error if the keys are revoked, the sequence is
     *         exhausted, the stored manifest's sequence is above the token
     *         sequence, the external signing key is the master key, the
     *         stored manifest's signing key or an earlier manifest's signing
     *         key, or a token with another signing key or key type is pending
     */
    std::string
    startToken(
        KeyType const& keyType,
        std::optional<PublicKey> const& externalSigningKey = std::nullopt);

    /**
     * Finishes the pending token with the master signature and, when the
     * signing key is external, the signing key's signature over the same
     * bytes.
     *
     * @throws std::runtime_error if no token is pending, a needed signature is
     *         missing, or the manifest does not verify
     */
    Finished
    finishToken(Blob const& masterSig, std::optional<Blob> const& signingSig = std::nullopt);

    /**
     * Makes a token signed with the master secret in this key file.
     *
     * @param keyType Key type of the token's signing key
     *
     * @throws std::runtime_error if the master key is external, a token is
     *         pending, the keys are revoked, the sequence is exhausted, or the
     *         stored manifest's sequence is above the token sequence
     */
    ValidatorToken
    createToken(KeyType const& keyType);

    /**
     * Returns the bytes a master signature over a revocation covers, as hex.
     */
    [[nodiscard]] std::string
    startRevoke() const;

    /**
     * Records the revocation and returns the base64 revocation manifest.
     *
     * @throws std::runtime_error if the signature does not verify
     */
    std::string
    finishRevoke(Blob const& masterSig);

    /**
     * Revokes the keys with the master secret in this key file.
     *
     * @throws std::runtime_error if the master key is external
     */
    std::string
    revoke();

    /**
     * Signs a string with the master key.
     *
     * @return The hex signature
     *
     * @throws std::runtime_error if the master key is external
     */
    [[nodiscard]] std::string
    sign(std::string const& data) const;

    /**
     * Signs hex-encoded bytes with the master key.
     *
     * @return The hex signature
     *
     * @throws std::runtime_error if the data is empty after trimming, is not
     *         hex, or the master key is external
     */
    [[nodiscard]] std::string
    signHex(std::string data) const;

    /**
     * The string a domain attestation signs, for the domain of this key.
     */
    [[nodiscard]] std::string
    attestationData() const;

    [[nodiscard]] PublicKey const&
    publicKey() const
    {
        return keys_.publicKey;
    }

    /**
     * True when the master secret is in the key file.
     */
    [[nodiscard]] bool
    hasSecret() const
    {
        return keys_.secretKey.has_value();
    }

    [[nodiscard]] bool
    revoked() const
    {
        return revoked_;
    }

    [[nodiscard]] std::string const&
    domain() const
    {
        return domain_;
    }

    /**
     * Sets the domain the next manifest carries.
     *
     * @throws std::runtime_error if the domain is not well formed, or a token
     *         is pending, since its manifest is already fixed for signing
     */
    void
    domain(std::string d);

    /**
     * The signing key of the pending token, a uov key as its validator
     * reference; unset when no token is pending.
     */
    [[nodiscard]] std::optional<PublicKey>
    pendingSigningKey() const
    {
        if (!pending_)
            return std::nullopt;
        return pending_->signingKey;
    }

    /**
     * The last manifest generated, serialized; empty if none.
     */
    [[nodiscard]] std::vector<std::uint8_t> const&
    manifest() const
    {
        return manifest_;
    }

    [[nodiscard]] std::uint32_t
    sequence() const
    {
        return tokenSequence_;
    }

private:
    [[nodiscard]] STObject
    partialManifest(std::uint32_t sequence, Pending const& pending) const;

    [[nodiscard]] STObject
    partialRevocation() const;

    /**
     * The last manifest generated, deserialized; empty if none.
     */
    [[nodiscard]] std::optional<Manifest>
    storedManifest() const;

    /**
     * Fixes the next manifest for @p pending and returns the bytes both its
     * signatures cover.
     *
     * @throws std::runtime_error if the keys are revoked, the sequence is
     *         exhausted, or the stored manifest's sequence is above the
     *         token sequence, which the next token would not exceed
     */
    Blob
    startPending(Pending const& pending);

    /**
     * Assembles and stores the manifest of @p pending from its signatures and
     * returns it as base64.
     */
    std::string
    finishPending(
        Pending const& pending,
        Blob const& masterSig,
        std::optional<Blob> const& signingSig);

    /**
     * Signs bytes with the master key.
     *
     * @throws std::runtime_error if the master key is external
     */
    [[nodiscard]] Blob
    masterSign(Slice const& data) const;

    // Signs bytes with a SHRINCS master secret: stateful with the next
    // counter of shrincsState_, or stateless when there is none.
    [[nodiscard]] Blob
    shrincsMasterSign(Slice const& data) const;

    void
    storeManifest(STObject const& st);

    void
    checkManifest() const;
};

}  // namespace xrpl
