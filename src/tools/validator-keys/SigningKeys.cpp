#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/contract.h>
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

#include <boost/algorithm/string.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::tools {

namespace {

// The bytes a manifest's signatures cover: the prefix, then the fields without
// the signatures. xrpl::sign signs the same bytes.
Blob
signingData(STObject const& st)
{
    return startMultiSigningData(st, HashPrefix::Manifest).getData();
}

// Every PublicKey has a type, so value_or never falls back.
[[nodiscard]] KeyType
keyTypeOf(PublicKey const& key)
{
    return publicKeyType(key).value_or(KeyType::Secp256k1);
}

[[nodiscard]] std::string
invalidField(std::string const& field)
{
    // The value is not repeated: it may be a secret.
    return "invalid \"" + field + "\" field";
}

[[nodiscard]] std::string
missingField(std::string const& field)
{
    return "missing \"" + field + "\" field";
}

char const* const kRevokedError = "Validator keys have been revoked.";
char const* const kExhaustedError =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
char const* const kNoSecretError = "This key file cannot be used to sign.";
char const* const kBadManifestError = "Manifest is not properly signed";
}  // namespace

std::string
tokenToBase64(ValidatorToken const& token)
{
    json::Value jv;
    jv["validation_secret_key"] = strHex(token.validationSecret);
    jv["manifest"] = token.manifest;

    return base64Encode(to_string(jv));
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

SigningKeys
SigningKeys::fromJson(json::Value const& jKeys)
{
    for (auto const* field : {"key_type", "secret_key", "token_sequence", "revoked"})
    {
        if (!jKeys.isMember(field))
            Throw<std::runtime_error>(missingField(field));
    }

    if (!jKeys["key_type"].isString())
        Throw<std::runtime_error>(invalidField("key_type"));
    auto const keyType = keyTypeFromString(jKeys["key_type"].asString());
    if (!keyType)
        Throw<std::runtime_error>(invalidField("key_type"));

    if (!jKeys["token_sequence"].isIntegral() || jKeys["token_sequence"].isBool() ||
        (jKeys["token_sequence"].isInt() && jKeys["token_sequence"].asInt() < 0))
        Throw<std::runtime_error>(invalidField("token_sequence"));
    auto const tokenSequence = jKeys["token_sequence"].asUInt();

    if (!jKeys["revoked"].isBool())
        Throw<std::runtime_error>(invalidField("revoked"));
    auto const revoked = jKeys["revoked"].asBool() ? Revoked::Yes : Revoked::No;

    auto keys = [&] {
        if (!jKeys["secret_key"].isString())
            Throw<std::runtime_error>(invalidField("secret_key"));
        if (jKeys["secret_key"].asString() == "external")
        {
            if (!jKeys.isMember("public_key"))
                Throw<std::runtime_error>(missingField("public_key"));
            if (!jKeys["public_key"].isString())
                Throw<std::runtime_error>(invalidField("public_key"));
            auto const pubKey =
                parseBase58<PublicKey>(TokenType::NodePublic, jKeys["public_key"].asString());
            if (!pubKey)
                Throw<std::runtime_error>(invalidField("public_key"));
            if (publicKeyType(*pubKey) != keyType)
            {
                Throw<std::runtime_error>(R"("key_type" does not match "public_key")");
            }
            return SigningKeys(*pubKey, tokenSequence, revoked);
        }
        auto const secret =
            parseBase58<SecretKey>(TokenType::NodePrivate, jKeys["secret_key"].asString());
        // A secret of another key type's size, such as a falcon or a 64-byte
        // sphincs secret under "key_type": "ed25519", derives no key.
        if (!secret || !tryDerivePublicKey(*keyType, *secret))
            Throw<std::runtime_error>(invalidField("secret_key"));
        return SigningKeys(*keyType, *secret, tokenSequence, revoked);
    }();

    if (jKeys.isMember("domain"))
    {
        if (!jKeys["domain"].isString())
            Throw<std::runtime_error>(invalidField("domain"));
        keys.setDomain(jKeys["domain"].asString());
    }

    if (jKeys.isMember("manifest"))
    {
        if (!jKeys["manifest"].isString())
            Throw<std::runtime_error>(invalidField("manifest"));
        auto bytes = strUnHex(jKeys["manifest"].asString());
        if (!bytes || bytes->empty())
            Throw<std::runtime_error>(invalidField("manifest"));
        keys.checkManifest(*bytes, revoked);
        keys.manifest_ = std::move(*bytes);
    }

    // A token that an earlier build left pending: its signer can hold a
    // signature for the next sequence, so that sequence is not used.
    if (jKeys.isMember("pending_token_secret") || jKeys.isMember("pending_signing_key"))
    {
        if (keys.tokenSequence_ == std::numeric_limits<std::uint32_t>::max())
            Throw<std::runtime_error>(invalidField("token_sequence"));
        ++keys.tokenSequence_;
    }
    return keys;
}

json::Value
SigningKeys::toJson() const
{
    json::Value jv;
    jv["key_type"] = to_string(keyTypeOf(publicKey_));
    jv["public_key"] = toBase58(TokenType::NodePublic, publicKey_);
    if (secretKey_)
    {
        jv["secret_key"] = toBase58(TokenType::NodePrivate, *secretKey_);
    }
    else
    {
        jv["secret_key"] = "external";
    }
    jv["token_sequence"] = json::UInt(tokenSequence_);
    jv["revoked"] = revoked_;
    if (!domain_.empty())
        jv["domain"] = domain_;
    if (!manifest_.empty())
        jv["manifest"] = strHex(makeSlice(manifest_));

    return jv;
}

STObject
SigningKeys::partialManifest(std::uint32_t sequence, PublicKey const& signingKey) const
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = publicKey_;
    st[sfSigningPubKey] = signingKey;
    if (!domain_.empty())
        st[sfDomain] = makeSlice(domain_);
    return st;
}

STObject
SigningKeys::partialRevocation() const
{
    STObject st(sfGeneric);
    st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
    st[sfPublicKey] = publicKey_;
    return st;
}

void
SigningKeys::checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const
{
    auto const m = deserializeManifest(bytes);
    if (!m || !m->verify() || m->masterKey != publicKey_ ||
        m->revoked() != (revoked == Revoked::Yes))
        Throw<std::runtime_error>(kBadManifestError);
}

void
SigningKeys::storeManifest(STObject const& st, Revoked revoked)
{
    Serializer s;
    st.add(s);
    std::vector<std::uint8_t> bytes(s.begin(), s.end());
    checkManifest(bytes, revoked);
    manifest_ = std::move(bytes);
    revoked_ = revoked == Revoked::Yes;
}

std::optional<Manifest>
SigningKeys::storedManifest() const
{
    if (manifest_.empty())
        return std::nullopt;
    return deserializeManifest(manifest_);
}

STObject
SigningKeys::nextManifest(PublicKey const& signingKey) const
{
    if (signingKey == publicKey_)
        Throw<std::runtime_error>("The signing key must differ from the master key");
    auto const stored = storedManifest();
    // ManifestCache::applyManifest looks the signing key up before it erases
    // the previous manifest's entry, so a reused one is BadEphemeralKey.
    if (stored && stored->signingKey == signingKey)
    {
        Throw<std::runtime_error>(
            "The signing key is the current manifest's; a server rejects a manifest that "
            "reuses it");
    }
    if (revoked_)
        Throw<std::runtime_error>(kRevokedError);
    if (tokenSequence_ >= std::numeric_limits<std::uint32_t>::max() - 1)
        Throw<std::runtime_error>(kExhaustedError);
    // A server keeps the highest sequence it has seen, so a token below the
    // stored manifest would be stale.
    if (stored && stored->sequence > tokenSequence_)
    {
        Throw<std::runtime_error>(
            "The stored manifest has sequence " + std::to_string(stored->sequence) +
            ", above token_sequence " + std::to_string(tokenSequence_) +
            "; a server would reject the next token as stale");
    }
    return partialManifest(tokenSequence_ + 1, signingKey);
}

Blob
SigningKeys::masterSignature(Signer const& master, Slice data) const
{
    if (!secretKey_ && master)
        return master(data);
    return masterSign(data);
}

std::string
SigningKeys::finishManifest(STObject st, Blob const& masterSig)
{
    st[sfMasterSignature] = makeSlice(masterSig);
    storeManifest(st, Revoked::No);
    ++tokenSequence_;
    return base64Encode(manifest_.data(), manifest_.size());
}

ValidatorToken
SigningKeys::createToken(KeyType keyType, Signer const& master)
{
    auto const secret = generateSecretKey(keyType, randomSeed());
    auto st = nextManifest(derivePublicKey(keyType, secret));
    auto const masterSig = masterSignature(master, makeSlice(signingData(st)));
    xrpl::sign(st, HashPrefix::Manifest, keyType, secret);
    auto manifest = finishManifest(std::move(st), masterSig);
    // The only second outcome is an exception from the copy of the secret.
    // LCOV_EXCL_BR_START
    return ValidatorToken{.manifest = std::move(manifest), .validationSecret = secret};
    // LCOV_EXCL_BR_STOP
}

std::string
SigningKeys::createManifest(
    PublicKey const& signingKey,
    Signer const& signing,
    Signer const& master)
{
    if (!signing)
        Throw<std::runtime_error>("The signing key's signature is needed");
    auto st = nextManifest(signingKey);
    auto const data = signingData(st);
    // The master's signature is asked for first, then the signing key's.
    auto const masterSig = masterSignature(master, makeSlice(data));
    st[sfSignature] = makeSlice(signing(makeSlice(data)));
    return finishManifest(std::move(st), masterSig);
}

std::string
SigningKeys::revoke(Signer const& master)
{
    STObject st = partialRevocation();
    st[sfMasterSignature] = makeSlice(masterSignature(master, makeSlice(signingData(st))));
    storeManifest(st, Revoked::Yes);
    return base64Encode(manifest_.data(), manifest_.size());
}

Blob
SigningKeys::masterSign(Slice data) const
{
    if (!secretKey_)
        Throw<std::runtime_error>(kNoSecretError);

    auto const sig = xrpl::sign(publicKey_, *secretKey_, data);
    return Blob(sig.begin(), sig.end());
}

std::string
SigningKeys::sign(std::string const& data) const
{
    return strHex(masterSign(makeSlice(data)));
}

std::string
SigningKeys::attestationData() const
{
    return "[domain-attestation-blob:" + domain_ + ":" +
        toBase58(TokenType::NodePublic, publicKey_) + "]";
}

void
SigningKeys::setDomain(std::string d)
{
    if (!d.empty() && !isProperlyFormedTomlDomain(d))
    {
        Throw<std::runtime_error>(
            "The domain field must use the '[host.][subdomain.]domain.tld' format");
    }

    domain_ = std::move(d);
}

}  // namespace xrpl::tools
