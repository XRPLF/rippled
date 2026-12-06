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
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::tools {

/**
 * Signs bytes with a key the tool does not hold, such as one in a hardware
 * signer, and returns the signature.
 */
using Signer = std::function<Blob(Slice)>;

/**
 * Whether a master key is revoked.
 */
enum class Revoked : bool { No = false, Yes = true };

/**
 * Encodes a token as the base64 JSON object written to [validator_token].
 *
 * @param token The manifest and the signing secret
 * @return The base64 text, in one line
 */
[[nodiscard]] std::string
tokenToBase64(ValidatorToken const& token);

/**
 * The master key of a validator or a validator-list publisher, as stored in
 * the key file, with the manifests, tokens and revocations the master key
 * signs.
 *
 * The secret key is optional. When it is absent the key file was created with
 * `create_external`, the master key never signs inside this process, and each
 * call that needs its signature takes a `Signer` that gets it.
 */
class SigningKeys
{
private:
    PublicKey const publicKey_;
    // Unset when the master key is held by an external signer.
    std::optional<SecretKey> const secretKey_;
    std::vector<std::uint8_t> manifest_;
    std::uint32_t tokenSequence_;
    bool revoked_;
    std::string domain_;

public:
    /**
     * Generates a new master key.
     *
     * @param keyType The master key's type
     * @param tokenSequence The sequence the first token follows
     */
    explicit SigningKeys(KeyType keyType, std::uint32_t tokenSequence = 0);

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
     * @return The keys
     *
     * @throws std::runtime_error if a field is missing or invalid, or the
     *         stored manifest is not a valid manifest for this key
     */
    [[nodiscard]] static SigningKeys
    fromJson(json::Value const& jKeys);

    /**
     * Returns the JSON object of the key file.
     *
     * @return The object, secret included
     */
    [[nodiscard]] json::Value
    toJson() const;

    /**
     * Makes a token: generates a signing key and the manifest that delegates
     * to it.
     *
     * @param keyType Key type of the token's signing key
     * @param master Signs for a master key held outside the key file; not
     *        called when the key file holds the master secret
     * @return The token
     *
     * @throws std::runtime_error if the keys are revoked, the sequence is
     *         exhausted, the stored manifest's sequence is above the token
     *         sequence, the master key is external and @p master is empty,
     *         or the manifest does not verify under the signatures
     */
    ValidatorToken
    createToken(KeyType keyType, Signer const& master = {});

    /**
     * Makes the manifest that delegates to a signing key held outside the
     * tool. The master's signature is made first, then the signing key's,
     * over the same bytes.
     *
     * @param signingKey The signing key
     * @param signing Signs with @p signingKey
     * @param master As for `createToken`
     * @return The manifest as base64
     *
     * @throws std::runtime_error as `createToken`, and if @p signing is
     *         empty, or @p signingKey is the master key or the stored
     *         manifest's signing key, which a server refuses to see again
     */
    std::string
    createManifest(PublicKey const& signingKey, Signer const& signing, Signer const& master = {});

    /**
     * Revokes the master key.
     *
     * @param master As for `createToken`
     * @return The revocation manifest as base64
     *
     * @throws std::runtime_error if the master key is external and
     *         @p master is empty, or the signature does not verify
     */
    std::string
    revoke(Signer const& master = {});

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
     * Returns the string a domain attestation signs, for this key's domain.
     *
     * @return The attestation string
     */
    [[nodiscard]] std::string
    attestationData() const;

    /**
     * Returns the master public key.
     *
     * @return The key
     */
    [[nodiscard]] PublicKey const&
    publicKey() const
    {
        return publicKey_;
    }

    /**
     * Returns whether the master key is revoked.
     *
     * @return True after a revocation was made or loaded
     */
    [[nodiscard]] bool
    isRevoked() const
    {
        return revoked_;
    }

    /**
     * Returns the domain the next manifest carries.
     *
     * @return The domain; empty if none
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
     * @throws std::runtime_error if the domain is not well formed
     */
    void
    setDomain(std::string d);

    /**
     * Returns the last manifest generated.
     *
     * @return The serialized manifest; empty if none
     */
    [[nodiscard]] std::vector<std::uint8_t> const&
    manifest() const
    {
        return manifest_;
    }

    /**
     * Returns the sequence of the last token made.
     *
     * @return The sequence; the next token has the next one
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

    // The last manifest generated, deserialized; nothing if none.
    [[nodiscard]] std::optional<Manifest>
    storedManifest() const;

    // The unsigned manifest of the next token, after the checks every token
    // passes. Throws if the keys are revoked, the sequence is exhausted, the
    // stored manifest's sequence is above the token sequence, or the signing
    // key is the master key or the stored manifest's.
    [[nodiscard]] STObject
    nextManifest(PublicKey const& signingKey) const;

    // The master key's signature: the key file's secret makes it; without
    // one, the signer given.
    [[nodiscard]] Blob
    masterSignature(Signer const& master, Slice data) const;

    // Adds the master signature, stores the manifest and takes its sequence.
    std::string
    finishManifest(STObject st, Blob const& masterSig);

    // Signs bytes with the master key. Throws if the master key is external.
    [[nodiscard]] Blob
    masterSign(Slice data) const;

    // Checks the manifest, then stores it and its revoked flag.
    void
    storeManifest(STObject const& st, Revoked revoked);

    // Throws unless the bytes are a manifest of this master key that
    // verifies and is a revocation exactly when one is expected.
    void
    checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const;
};

}  // namespace xrpl::tools
