#include <tools/validator-keys/SigningKeys.h>

#include <tools/validator-keys/Error.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/safe_cast.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

/**
 * The bytes a manifest's signatures cover: the prefix, then the fields without
 * the signatures. xrpl::sign signs the same bytes.
 */
[[nodiscard]] Blob
signingData(STObject const& manifestObject)
{
    return startMultiSigningData(manifestObject, HashPrefix::Manifest).getData();
}

[[nodiscard]] std::string
invalidField(std::string_view field)
{
    // The value is not repeated: it may be a secret.
    return std::format("invalid \"{}\" field", field);
}

[[nodiscard]] std::string
missingField(std::string_view field)
{
    return std::format("missing \"{}\" field", field);
}

constexpr auto kRevokedError = "Validator keys have been revoked.";
constexpr auto kExhaustedError =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
constexpr auto kNoSecretError = "This key file cannot be used to sign.";
constexpr auto kBadManifestError = "Manifest is not properly signed";

}  // namespace

std::string
tokenToBase64(ValidatorToken const& token)
{
    json::Value tokenObject;
    tokenObject["validation_secret_key"] = strHex(token.validationSecret);
    tokenObject["manifest"] = token.manifest;

    return base64Encode(to_string(tokenObject));
}

std::optional<PublicKey>
acceptedKey(Slice bytes)
{
    // Any signature with S = 0 verifies under a small-order Ed25519 key.
    if (!publicKeyType(bytes) || isWeakEd25519Key(bytes))
        return std::nullopt;
    return PublicKey(bytes);
}

std::optional<Manifest>
parseManifest(std::string_view base64)
{
    if (base64.size() > kMaxManifestBase64)
        return std::nullopt;
    auto manifest = deserializeManifest(base64Decode(base64));
    if (!manifest || !manifest->verify())
        return std::nullopt;
    if (!acceptedKey(manifest->masterKey.slice()))
        return std::nullopt;
    if (manifest->signingKey && !acceptedKey(manifest->signingKey->slice()))
        return std::nullopt;
    return manifest;
}

std::optional<PublicKey>
parseHexKey(std::string_view hex)
{
    auto const bytes = strUnHex(hex);
    if (!bytes)
        return std::nullopt;
    return acceptedKey(makeSlice(*bytes));
}

std::optional<std::string>
decodeBase64Exact(std::string_view data)
{
    auto bytes = base64Decode(data);
    if (base64Encode(bytes) != data)
        return std::nullopt;
    return bytes;
}

KeyType
keyTypeOf(PublicKey const& key)
{
    // Every PublicKey has a type, so value_or never falls back.
    return publicKeyType(key).value_or(KeyType::Secp256k1);
}

SigningKeys::SigningKeys(KeyType keyType, std::uint32_t tokenSequence)
    : SigningKeys(keyType, generateKeyPair(keyType, randomSeed()).second, tokenSequence)
{
}

SigningKeys::SigningKeys(
    KeyType keyType,
    SecretKey const& secretKey,
    std::uint32_t tokenSequence,
    Revoked revoked)
    : publicKey_(derivePublicKey(keyType, secretKey))
    , secretKey_(secretKey)
    , tokenSequence_(tokenSequence)
    , revoked_(revoked == Revoked::Yes)
{
}

SigningKeys::SigningKeys(PublicKey const& publicKey, std::uint32_t tokenSequence, Revoked revoked)
    : publicKey_(publicKey), tokenSequence_(tokenSequence), revoked_(revoked == Revoked::Yes)
{
}

Expected<SigningKeys>
SigningKeys::fromJson(json::Value const& keyFileContents)
{
    for (auto const* field : {"key_type", "secret_key", "token_sequence", "revoked"})
    {
        if (!keyFileContents.isMember(field))
            return runtimeError(missingField(field));
    }

    if (!keyFileContents["key_type"].isString())
        return runtimeError(invalidField("key_type"));
    auto const keyType = keyTypeFromString(keyFileContents["key_type"].asString());
    if (!keyType)
        return runtimeError(invalidField("key_type"));

    if (!keyFileContents["token_sequence"].isIntegral() ||
        keyFileContents["token_sequence"].isBool() ||
        (keyFileContents["token_sequence"].isInt() &&
         keyFileContents["token_sequence"].asInt() < 0))
        return runtimeError(invalidField("token_sequence"));
    auto const tokenSequence = keyFileContents["token_sequence"].asUInt();

    if (!keyFileContents["revoked"].isBool())
        return runtimeError(invalidField("revoked"));
    auto const revoked = keyFileContents["revoked"].asBool() ? Revoked::Yes : Revoked::No;

    auto loaded = [&] -> Expected<SigningKeys> {
        if (!keyFileContents["secret_key"].isString())
            return runtimeError(invalidField("secret_key"));
        if (keyFileContents["secret_key"].asString() == "external")
        {
            if (!keyFileContents.isMember("public_key"))
                return runtimeError(missingField("public_key"));
            if (!keyFileContents["public_key"].isString())
                return runtimeError(invalidField("public_key"));
            auto const masterKey = parseBase58<PublicKey>(
                TokenType::NodePublic, keyFileContents["public_key"].asString());
            if (!masterKey || !acceptedKey(masterKey->slice()))
                return runtimeError(invalidField("public_key"));
            if (publicKeyType(*masterKey) != keyType)
            {
                return runtimeError(R"("key_type" does not match "public_key")");
            }
            return SigningKeys(*masterKey, tokenSequence, revoked);
        }
        auto const secret = parseBase58<SecretKey>(
            TokenType::NodePrivate, keyFileContents["secret_key"].asString());
        if (!secret)
            return runtimeError(invalidField("secret_key"));
        return SigningKeys(*keyType, *secret, tokenSequence, revoked);
    }();
    if (!loaded)
        return std::unexpected(loaded.error());
    auto& keys = *loaded;

    if (keyFileContents.isMember("domain"))
    {
        if (!keyFileContents["domain"].isString())
            return runtimeError(invalidField("domain"));
        // An empty domain is no domain.
        if (auto domain = keyFileContents["domain"].asString(); !domain.empty())
        {
            if (auto const set = keys.setDomain(std::move(domain)); !set)
                return std::unexpected(set.error());
        }
    }

    if (keyFileContents.isMember("manifest"))
    {
        if (!keyFileContents["manifest"].isString())
            return runtimeError(invalidField("manifest"));
        auto bytes = strUnHex(keyFileContents["manifest"].asString());
        if (!bytes || bytes->empty())
            return runtimeError(invalidField("manifest"));
        if (auto const checked = keys.checkManifest(*bytes, revoked); !checked)
            return std::unexpected(checked.error());
        keys.manifest_ = std::move(*bytes);
    }

    // A token that an earlier build left pending: its signer can hold a
    // signature for the next sequence, so that sequence is not used.
    if (keyFileContents.isMember("pending_token_secret") ||
        keyFileContents.isMember("pending_signing_key"))
    {
        if (keys.tokenSequence_ == std::numeric_limits<std::uint32_t>::max())
            return runtimeError(invalidField("token_sequence"));
        ++keys.tokenSequence_;
    }
    return loaded;
}

json::Value
SigningKeys::toJson() const
{
    json::Value keyFileContents;
    keyFileContents["key_type"] = to_string(keyTypeOf(publicKey_));
    keyFileContents["public_key"] = toBase58(TokenType::NodePublic, publicKey_);
    if (secretKey_)
    {
        keyFileContents["secret_key"] = toBase58(TokenType::NodePrivate, *secretKey_);
    }
    else
    {
        keyFileContents["secret_key"] = "external";
    }
    keyFileContents["token_sequence"] = safeCast<json::UInt>(tokenSequence_);
    keyFileContents["revoked"] = revoked_;
    if (domain_)
        keyFileContents["domain"] = *domain_;
    if (manifest_)
        keyFileContents["manifest"] = strHex(makeSlice(*manifest_));

    return keyFileContents;
}

Expected<void>
SigningKeys::checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const
{
    if (auto const manifest = deserializeManifest(bytes); !manifest || !manifest->verify() ||
        manifest->masterKey != publicKey_ || manifest->revoked() != (revoked == Revoked::Yes))
        return runtimeError(kBadManifestError);
    return {};
}

Expected<std::string>
SigningKeys::storeManifest(STObject const& manifestObject, Revoked revoked)
{
    Serializer serializer;
    manifestObject.add(serializer);
    std::vector<std::uint8_t> bytes(serializer.begin(), serializer.end());
    if (auto const checked = checkManifest(bytes, revoked); !checked)
        return std::unexpected(checked.error());
    auto base64 = base64Encode(bytes.data(), bytes.size());
    manifest_ = std::move(bytes);
    revoked_ = revoked == Revoked::Yes;
    return base64;
}

std::optional<Manifest>
SigningKeys::storedManifest() const
{
    if (!manifest_)
        return std::nullopt;
    return deserializeManifest(*manifest_);
}

Expected<STObject>
SigningKeys::nextManifest(PublicKey const& signingKey) const
{
    if (signingKey == publicKey_)
        return runtimeError("The signing key must differ from the master key");
    auto const stored = storedManifest();
    // ManifestCache::applyManifest looks the signing key up before it erases
    // the previous manifest's entry, so a reused one is BadEphemeralKey.
    if (stored && stored->signingKey == signingKey)
    {
        return runtimeError(
            "The signing key is the current manifest's; a server rejects a manifest that "
            "reuses it");
    }
    if (revoked_)
        return runtimeError(kRevokedError);
    if (tokenSequence_ >= std::numeric_limits<std::uint32_t>::max() - 1)
        return runtimeError(kExhaustedError);
    // A server keeps the highest sequence it has seen, so a token below the
    // stored manifest would be stale.
    if (stored && stored->sequence > tokenSequence_)
    {
        return runtimeError(
            std::format(
                "The stored manifest has sequence {}, above token_sequence {}; a server would "
                "reject the next token as stale",
                stored->sequence,
                tokenSequence_));
    }
    STObject manifestObject(sfGeneric);
    manifestObject[sfSequence] = tokenSequence_ + 1;
    manifestObject[sfPublicKey] = publicKey_;
    manifestObject[sfSigningPubKey] = signingKey;
    if (domain_)
        manifestObject[sfDomain] = makeSlice(*domain_);
    return manifestObject;
}

Expected<Blob>
SigningKeys::masterSignature(Signer const& master, Slice data) const
{
    if (!secretKey_ && master)
        return master(data);
    return masterSign(data);
}

Expected<std::string>
SigningKeys::finishManifest(STObject manifestObject, Blob const& masterKeySignature)
{
    manifestObject[sfMasterSignature] = makeSlice(masterKeySignature);
    auto base64 = storeManifest(manifestObject, Revoked::No);
    if (!base64)
        return std::unexpected(base64.error());
    ++tokenSequence_;
    return base64;
}

Expected<ValidatorToken>
SigningKeys::createToken(KeyType keyType)
{
    return createToken(keyType, Signer{});
}

Expected<ValidatorToken>
SigningKeys::createToken(KeyType keyType, Signer const& master)
{
    auto const secret = generateSecretKey(keyType, randomSeed());
    auto manifestObject = nextManifest(derivePublicKey(keyType, secret));
    if (!manifestObject)
        return std::unexpected(manifestObject.error());
    auto const masterKeySignature =
        masterSignature(master, makeSlice(signingData(*manifestObject)));
    if (!masterKeySignature)
        return std::unexpected(masterKeySignature.error());
    xrpl::sign(*manifestObject, HashPrefix::Manifest, keyType, secret);
    auto manifest = finishManifest(std::move(*manifestObject), *masterKeySignature);
    if (!manifest)
        return std::unexpected(manifest.error());
    // The only second outcome is an exception from the copy of the secret.
    // LCOV_EXCL_BR_START
    return ValidatorToken{.manifest = std::move(*manifest), .validationSecret = secret};
    // LCOV_EXCL_BR_STOP
}

Expected<std::string>
SigningKeys::createManifest(PublicKey const& signingKey, Signer const& signing)
{
    return createManifest(signingKey, signing, Signer{});
}

Expected<std::string>
SigningKeys::createManifest(
    PublicKey const& signingKey,
    Signer const& signing,
    Signer const& master)
{
    if (!signing)
        return runtimeError("The signing key's signature is needed");
    auto manifestObject = nextManifest(signingKey);
    if (!manifestObject)
        return std::unexpected(manifestObject.error());
    auto const data = signingData(*manifestObject);
    // The master's signature is asked for first, then the signing key's.
    auto const masterKeySignature = masterSignature(master, makeSlice(data));
    if (!masterKeySignature)
        return std::unexpected(masterKeySignature.error());
    auto const signature = signing(makeSlice(data));
    if (!signature)
        return std::unexpected(signature.error());
    (*manifestObject)[sfSignature] = makeSlice(*signature);
    return finishManifest(std::move(*manifestObject), *masterKeySignature);
}

Expected<std::string>
SigningKeys::revoke()
{
    return revoke(Signer{});
}

Expected<std::string>
SigningKeys::revoke(Signer const& master)
{
    STObject manifestObject(sfGeneric);
    manifestObject[sfSequence] = std::numeric_limits<std::uint32_t>::max();
    manifestObject[sfPublicKey] = publicKey_;
    auto const signature = masterSignature(master, makeSlice(signingData(manifestObject)));
    if (!signature)
        return std::unexpected(signature.error());
    manifestObject[sfMasterSignature] = makeSlice(*signature);
    return storeManifest(manifestObject, Revoked::Yes);
}

Expected<Blob>
SigningKeys::masterSign(Slice data) const
{
    if (!secretKey_)
        return runtimeError(kNoSecretError);

    auto const signature = xrpl::sign(publicKey_, *secretKey_, data);
    return Blob(signature.begin(), signature.end());
}

Expected<std::string>
SigningKeys::sign(std::string_view data) const
{
    auto const signature = masterSign(makeSlice(data));
    if (!signature)
        return std::unexpected(signature.error());
    return strHex(*signature);
}

std::string
SigningKeys::attestationData() const
{
    return std::format(
        "[domain-attestation-blob:{}:{}]",
        domain_.value_or(""),
        toBase58(TokenType::NodePublic, publicKey_));
}

Expected<void>
SigningKeys::setDomain(std::optional<std::string> newDomain)
{
    if (newDomain && !isProperlyFormedTomlDomain(*newDomain))
    {
        return runtimeError("The domain field must use the '[host.][subdomain.]domain.tld' format");
    }

    domain_ = std::move(newDomain);
    return {};
}

}  // namespace xrpl::tools
