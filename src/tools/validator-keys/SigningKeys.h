#pragma once

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/server/Manifest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::tools {

/**
 * Whether a master key is revoked.
 */
enum class Revoked : bool { No = false, Yes = true };

/**
 * Returns the token as the base64 JSON object written to [validator_token].
 */
[[nodiscard]] std::string
tokenToBase64(ValidatorToken const& token);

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
        PublicKey publicKey;
        // Unset when the master key is held by an external signer.
        std::optional<SecretKey> secretKey;

        Keys() = delete;
        explicit Keys(std::pair<PublicKey, SecretKey> const& p)
            : publicKey(p.first), secretKey(p.second)
        {
        }
        explicit Keys(PublicKey const& pub) : publicKey(pub), secretKey(std::nullopt)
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

    /**
     * Generates a new master key.
     *
     * @param keyType The master key's type
     */
    explicit SigningKeys(KeyType keyType);

    /**
     * Holds a master key whose secret this key file stores.
     *
     * @param keyType The master key's type
     * @param secretKey The master secret
     * @param tokenSequence The sequence of the last token made
     * @param revoked Whether the master key is revoked
     */
    SigningKeys(
        KeyType keyType,
        SecretKey const& secretKey,
        std::uint32_t tokenSequence,
        Revoked revoked = Revoked::No);

    /**
     * Holds a master key whose secret an external signer holds. The key file
     * is written with `"secret_key": "external"`.
     *
     * @param publicKey The master public key; its type is the key type
     * @param tokenSequence The sequence of the last token made
     * @param revoked Whether the master key is revoked
     */
    explicit SigningKeys(
        PublicKey const& publicKey,
        std::uint32_t tokenSequence = 0,
        Revoked revoked = Revoked::No);

    /**
     * Returns SigningKeys read from the JSON of a key file.
     *
     * @param jKeys The key file's JSON object
     * @param keyFile The key file's name, for error messages
     * @return The keys
     *
     * @throws std::runtime_error if a field is missing or invalid, or the
     *         stored manifest is not a valid manifest for this key
     */
    [[nodiscard]] static SigningKeys
    fromJson(json::Value const& jKeys, std::string const& keyFile);

    /**
     * Returns the JSON object of the key file.
     *
     * @return The object, secret included
     */
    [[nodiscard]] json::Value
    toJson() const;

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
     * @param keyType Key type of a generated signing key
     * @param externalSigningKey The signing key, when its secret is held
     *        outside
     * @return The bytes to sign, as hex
     *
     * @throws std::runtime_error if the keys are revoked, the sequence is
     *         exhausted, the stored manifest's sequence is above the token
     *         sequence, the external signing key is the master key or the
     *         stored manifest's signing key, or a token with another signing
     *         key or key type is pending
     */
    std::string
    startToken(KeyType keyType, std::optional<PublicKey> const& externalSigningKey = std::nullopt);

    /**
     * Finishes the pending token with the master signature and, when the
     * signing key is external, the signing key's signature over the same
     * bytes.
     *
     * @param masterSig The master key's signature
     * @param signingSig The external signing key's signature
     * @return The manifest and, when generated here, the signing secret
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
     * @return The token
     *
     * @throws std::runtime_error if the master key is external, a token is
     *         pending, the keys are revoked, the sequence is exhausted, or the
     *         stored manifest's sequence is above the token sequence
     */
    ValidatorToken
    createToken(KeyType keyType);

    /**
     * Returns the bytes a master signature over a revocation covers.
     *
     * @return The bytes as hex
     */
    [[nodiscard]] std::string
    startRevoke() const;

    /**
     * Records the revocation.
     *
     * @param masterSig The master key's signature over `startRevoke`'s bytes
     * @return The revocation manifest as base64
     *
     * @throws std::runtime_error if the signature does not verify
     */
    std::string
    finishRevoke(Blob const& masterSig);

    /**
     * Revokes the keys with the master secret in this key file.
     *
     * @return The revocation manifest as base64
     *
     * @throws std::runtime_error if the master key is external
     */
    std::string
    revoke();

    /**
     * Signs a string with the master key.
     *
     * @param data The string to sign
     * @return The hex signature
     *
     * @throws std::runtime_error if the master key is external
     */
    [[nodiscard]] std::string
    sign(std::string const& data) const;

    /**
     * Signs hex-encoded bytes with the master key.
     *
     * @param data The bytes as hex; surrounding whitespace is ignored
     * @return The hex signature
     *
     * @throws std::runtime_error if the data is empty after trimming, is not
     *         hex, or the master key is external
     */
    [[nodiscard]] std::string
    signHex(std::string data) const;

    /**
     * Returns the string a domain attestation signs, for this key's domain.
     *
     * @return The attestation string
     */
    [[nodiscard]] std::string
    attestationData() const;

    /**
     * Returns the master public key.
     */
    [[nodiscard]] PublicKey const&
    publicKey() const
    {
        return keys_.publicKey;
    }

    /**
     * Returns whether the master key is revoked.
     */
    [[nodiscard]] bool
    isRevoked() const
    {
        return revoked_;
    }

    /**
     * Returns the domain the next manifest carries; empty if none.
     */
    [[nodiscard]] std::string const&
    domain() const
    {
        return domain_;
    }

    /**
     * Sets the domain the next manifest carries.
     *
     * @param d The domain, or empty for none
     *
     * @throws std::runtime_error if the domain is not well formed, or a token
     *         is pending, since its manifest is already fixed for signing
     */
    void
    setDomain(std::string d);

    /**
     * Returns the last manifest generated, serialized; empty if none.
     */
    [[nodiscard]] std::vector<std::uint8_t> const&
    manifest() const
    {
        return manifest_;
    }

    /**
     * Returns the sequence of the last token made.
     */
    [[nodiscard]] std::uint32_t
    sequence() const
    {
        return tokenSequence_;
    }

private:
    [[nodiscard]] STObject
    partialManifest(std::uint32_t sequence, PublicKey const& signingKey) const;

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

    // Checks the manifest, then stores it and its revoked flag.
    void
    storeManifest(STObject const& st, Revoked revoked);

    // Throws unless @p bytes are a manifest of this master key that verifies
    // and is revoked exactly when @p revoked is.
    void
    checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const;
};

}  // namespace xrpl::tools
