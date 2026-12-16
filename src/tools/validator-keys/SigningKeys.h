#pragma once

#include <tools/validator-keys/Error.h>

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
#include <string_view>
#include <vector>

namespace xrpl::tools {

/**
 * Signs bytes with a key the tool does not hold, such as one in a hardware
 * signer, and returns the signature, or the error that left it without one.
 */
using Signer = std::function<Expected<Blob>(Slice)>;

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
 * Makes a public key from its bytes.
 *
 * Each public key that enters the tool passes through this function. A key
 * is accepted when it has 33 bytes with a type byte a server accepts, and it
 * is not a weak Ed25519 key (`isWeakEd25519Key`): such a key verifies a
 * signature that nobody made.
 *
 * @param bytes The bytes of the key
 * @return The key, or nothing if the tool does not accept it
 */
[[nodiscard]] std::optional<PublicKey>
acceptedKey(Slice bytes);

/**
 * Parses a base64 manifest the way a server reads one in a list: at most
 * `kMaxManifestBase64` characters, and its signatures verify.
 *
 * A manifest with a key that `acceptedKey` refuses is refused too.
 *
 * @param base64 The manifest as base64
 * @return The manifest, or nothing if it is too long, does not
 *         deserialize and verify, or holds a key that is not accepted
 */
[[nodiscard]] std::optional<Manifest>
parseManifest(std::string_view base64);

/**
 * Parses a public key given as hex, with the rules of `acceptedKey`.
 *
 * @param hex The key as hex
 * @return The key, or nothing if @p hex is not one
 */
[[nodiscard]] std::optional<PublicKey>
parseHexKey(std::string_view hex);

/**
 * Decodes canonical base64, or nothing.
 *
 * The base64Decode function returns partial data for invalid input, so the
 * decoded bytes must encode back to @p data.
 *
 * @param data The base64 text
 * @return The decoded bytes, or nothing if @p data is not canonical base64
 */
[[nodiscard]] std::optional<std::string>
decodeBase64Exact(std::string_view data);

/**
 * Returns the type of a public key.
 *
 * @param key The key
 * @return The key's type
 */
[[nodiscard]] KeyType
keyTypeOf(PublicKey const& key);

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
    // Unset until a token or a revocation is made or loaded.
    std::optional<std::vector<std::uint8_t>> manifest_;
    std::uint32_t tokenSequence_;
    bool revoked_;
    // Unset when the next manifest carries no domain.
    std::optional<std::string> domain_;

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
     * Holds a master key whose secret an external signer holds.
     *
     * The key file is written with `"secret_key": "external"`.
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
     * @param keyFileContents The key file's JSON object
     * @return The keys, or an error if a field is missing or invalid, or the
     *         stored manifest is not a valid manifest for this key
     */
    [[nodiscard]] static Expected<SigningKeys>
    fromJson(json::Value const& keyFileContents);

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
     * @return The token, or an error if the keys are revoked, the sequence
     *         is exhausted, the stored manifest's sequence is above the token
     *         sequence, the master key is external and no signer signs for
     *         it, or the manifest does not verify under the signatures
     */
    [[nodiscard]] Expected<ValidatorToken>
    createToken(KeyType keyType);

    /**
     * @copydoc createToken(KeyType)
     *
     * @param master Signs for a master key held outside the key file; not
     *        called when the key file holds the master secret
     */
    [[nodiscard]] Expected<ValidatorToken>
    createToken(KeyType keyType, Signer const& master);

    /**
     * Makes the manifest that delegates to a signing key held outside the
     * tool.
     *
     * The master's signature is made first, then the signing key's, over the
     * same bytes.
     *
     * @param signingKey The signing key
     * @param signing Signs with @p signingKey
     * @return The manifest as base64, or an error as for `createToken`, and
     *         if @p signing is empty or returns an error, or @p signingKey is
     *         the master key or the stored manifest's signing key, which a
     *         server refuses to see again
     */
    [[nodiscard]] Expected<std::string>
    createManifest(PublicKey const& signingKey, Signer const& signing);

    /**
     * @copydoc createManifest(PublicKey const&, Signer const&)
     *
     * @param master As for `createToken`
     */
    [[nodiscard]] Expected<std::string>
    createManifest(PublicKey const& signingKey, Signer const& signing, Signer const& master);

    /**
     * Revokes the master key.
     *
     * @return The revocation manifest as base64, or an error if the master
     *         key is external and no signer signs for it, or the signature
     *         does not verify
     */
    [[nodiscard]] Expected<std::string>
    revoke();

    /**
     * @copydoc revoke()
     *
     * @param master As for `createToken`
     */
    [[nodiscard]] Expected<std::string>
    revoke(Signer const& master);

    /**
     * Signs a string with the master key.
     *
     * @param data The string to sign
     * @return The hex signature, or an error if the master key is external
     */
    [[nodiscard]] Expected<std::string>
    sign(std::string_view data) const;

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
     * @return The domain; nothing if none
     */
    [[nodiscard]] std::optional<std::string> const&
    domain() const
    {
        return domain_;
    }

    /**
     * Sets the domain the next manifest carries.
     *
     * @param newDomain The domain, or nothing for none
     * @return Nothing, or an error if the domain is not well formed; the
     *         domain is then unchanged
     */
    [[nodiscard]] Expected<void>
    setDomain(std::optional<std::string> newDomain);

    /**
     * Returns the last manifest generated.
     *
     * @return The serialized manifest; nothing if none
     */
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> const&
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

    /**
     * Returns the last manifest generated, deserialized.
     *
     * @return The manifest; nothing if none
     */
    [[nodiscard]] std::optional<Manifest>
    storedManifest() const;

private:
    // The unsigned manifest of the next token, after the checks every token
    // passes. Returns an error if the keys are revoked, the sequence is exhausted,
    // the stored manifest's sequence is above the token sequence, or the
    // signing key is the master key or the stored manifest's.
    [[nodiscard]] Expected<STObject>
    nextManifest(PublicKey const& signingKey) const;

    // The master key's signature: the key file's secret makes it; without
    // one, the signer given.
    [[nodiscard]] Expected<Blob>
    masterSignature(Signer const& master, Slice data) const;

    // Adds the master signature, stores the manifest and takes its sequence.
    [[nodiscard]] Expected<std::string>
    finishManifest(STObject manifestObject, Blob const& masterKeySignature);

    // Signs bytes with the master key. Returns an error if the master key is
    // external.
    [[nodiscard]] Expected<Blob>
    masterSign(Slice data) const;

    // Checks the manifest, then stores it and its revoked flag. Returns the
    // stored manifest as base64.
    [[nodiscard]] Expected<std::string>
    storeManifest(STObject const& manifestObject, Revoked revoked);

    // Returns an error unless the bytes are a manifest of this master key that
    // verifies and is a revocation exactly when one is expected.
    [[nodiscard]] Expected<void>
    checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const;
};

}  // namespace xrpl::tools
