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

#include <array>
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

char const* const kRevokedError = "Validator keys have been revoked.";
char const* const kExhaustedError =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
char const* const kNoSecretError = "This key file cannot be used to sign.";
char const* const kBadManifestError = "Manifest is not properly signed";
char const* const kPendingError =
    "A token is pending: finish it with finish_token before starting another";

}  // namespace

std::string
tokenToBase64(ValidatorToken const& token)
{
    json::Value jv;
    jv["validation_secret_key"] = strHex(token.validationSecret);
    jv["manifest"] = token.manifest;

    return base64Encode(to_string(jv));
}

SigningKeys::SigningKeys(KeyType keyType)
    : keyType_(keyType)
    , keys_(generateKeyPair(keyType_, randomSeed()))
    , tokenSequence_(0)
    , revoked_(false)
{
}

SigningKeys::SigningKeys(
    KeyType keyType,
    SecretKey const& secretKey,
    std::uint32_t tokenSequence,
    Revoked revoked)
    : keyType_(keyType)
    , keys_(std::pair{derivePublicKey(keyType_, secretKey), secretKey})
    , tokenSequence_(tokenSequence)
    , revoked_(revoked == Revoked::Yes)
{
}

// Every PublicKey has a type, so value_or never falls back.
SigningKeys::SigningKeys(PublicKey const& publicKey, std::uint32_t tokenSequence, Revoked revoked)
    : keyType_(publicKeyType(publicKey).value_or(KeyType::Secp256k1))
    , keys_(publicKey)
    , tokenSequence_(tokenSequence)
    , revoked_(revoked == Revoked::Yes)
{
}

SigningKeys
SigningKeys::fromJson(json::Value const& jKeys, std::string const& keyFile)
{
    static constexpr std::array<char const*, 4> kRequiredFields{
        {"key_type", "secret_key", "token_sequence", "revoked"},
    };

    for (auto const* field : kRequiredFields)
    {
        if (!jKeys.isMember(field))
        {
            Throw<std::runtime_error>(
                "Key file '" + keyFile + "' is missing \"" + field + "\" field");
        }
    }

    // The value is not repeated: it may be a secret.
    auto const invalidField = [&keyFile](std::string const& field) {
        return "Key file '" + keyFile + "' contains invalid \"" + field + "\" field";
    };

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
        if (jKeys["secret_key"].asString() == "external")
        {
            if (!jKeys.isMember("public_key"))
            {
                Throw<std::runtime_error>(
                    "Key file '" + keyFile + "' is missing \"public_key\" field");
            }
            auto const pubKey =
                parseBase58<PublicKey>(TokenType::NodePublic, jKeys["public_key"].asString());
            if (!pubKey)
                Throw<std::runtime_error>(invalidField("public_key"));
            if (publicKeyType(*pubKey) != keyType)
            {
                Throw<std::runtime_error>(
                    "Key file '" + keyFile +
                    R"(' has a "key_type" that does not match "public_key")");
            }
            return SigningKeys(*pubKey, tokenSequence, revoked);
        }
        auto const secret =
            parseBase58<SecretKey>(TokenType::NodePrivate, jKeys["secret_key"].asString());
        if (!secret)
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

    bool const hasSecret = jKeys.isMember("pending_token_secret");
    bool const hasSigningKey = jKeys.isMember("pending_signing_key");
    if (hasSecret || hasSigningKey)
    {
        if (hasSecret && hasSigningKey)
        {
            Throw<std::runtime_error>(
                "Key file '" + keyFile +
                R"(' has both "pending_token_secret" and "pending_signing_key")");
        }
        if (hasSecret)
        {
            if (!jKeys.isMember("pending_key_type"))
            {
                Throw<std::runtime_error>(
                    "Key file '" + keyFile + "' is missing \"pending_key_type\" field");
            }
            auto const pendingKeyType = keyTypeFromString(jKeys["pending_key_type"].asString());
            if (!pendingKeyType)
                Throw<std::runtime_error>(invalidField("pending_key_type"));
            if (!jKeys["pending_token_secret"].isString())
                Throw<std::runtime_error>(invalidField("pending_token_secret"));
            auto const secret = parseBase58<SecretKey>(
                TokenType::NodePrivate, jKeys["pending_token_secret"].asString());
            if (!secret)
                Throw<std::runtime_error>(invalidField("pending_token_secret"));
            keys.pending_ = Pending{
                .signingKey = derivePublicKey(*pendingKeyType, *secret),
                .generated = GeneratedKey{.keyType = *pendingKeyType, .secretKey = *secret},
            };
        }
        else
        {
            if (!jKeys["pending_signing_key"].isString())
                Throw<std::runtime_error>(invalidField("pending_signing_key"));
            auto const signingKey = parseBase58<PublicKey>(
                TokenType::NodePublic, jKeys["pending_signing_key"].asString());
            if (!signingKey)
                Throw<std::runtime_error>(invalidField("pending_signing_key"));
            keys.pending_ = Pending{.signingKey = *signingKey, .generated = std::nullopt};
        }
    }

    return keys;
}

json::Value
SigningKeys::toJson() const
{
    json::Value jv;
    jv["key_type"] = to_string(keyType_);
    jv["public_key"] = toBase58(TokenType::NodePublic, keys_.publicKey);
    if (keys_.secretKey)
    {
        jv["secret_key"] = toBase58(TokenType::NodePrivate, *keys_.secretKey);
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
    if (pending_)
    {
        if (auto const& generated = pending_->generated)
        {
            jv["pending_key_type"] = to_string(generated->keyType);
            jv["pending_token_secret"] = toBase58(TokenType::NodePrivate, generated->secretKey);
        }
        else
        {
            jv["pending_signing_key"] = toBase58(TokenType::NodePublic, pending_->signingKey);
        }
    }

    return jv;
}

STObject
SigningKeys::partialManifest(std::uint32_t sequence, PublicKey const& signingKey) const
{
    STObject st(sfGeneric);
    st[sfSequence] = sequence;
    st[sfPublicKey] = keys_.publicKey;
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
    st[sfPublicKey] = keys_.publicKey;
    return st;
}

void
SigningKeys::checkManifest(std::vector<std::uint8_t> const& bytes, Revoked revoked) const
{
    auto const m = deserializeManifest(bytes);
    if (!m || !m->verify() || m->masterKey != keys_.publicKey ||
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

std::string
SigningKeys::startToken(KeyType keyType, std::optional<PublicKey> const& externalSigningKey)
{
    if (externalSigningKey && *externalSigningKey == keys_.publicKey)
        Throw<std::runtime_error>("The signing key must differ from the master key");
    // ManifestCache::applyManifest looks the signing key up before it erases
    // the previous manifest's entry, so a reused one is BadEphemeralKey.
    if (auto const stored = storedManifest();
        externalSigningKey && stored && stored->signingKey == *externalSigningKey)
    {
        Throw<std::runtime_error>(
            "The signing key is the current manifest's; a server rejects a manifest that "
            "reuses it");
    }

    if (pending_)
    {
        // The pending manifest is fixed: the same request gets its bytes again so a
        // lost signature can be made over them, and another request would discard
        // the generated secret or the bytes an external signer already signed.
        bool const same = externalSigningKey
            ? !pending_->generated && pending_->signingKey == *externalSigningKey
            : pending_->generated && pending_->generated->keyType == keyType;
        if (!same)
            Throw<std::runtime_error>(kPendingError);
        auto const pending = *pending_;
        return strHex(startPending(pending));
    }

    if (externalSigningKey)
    {
        return strHex(
            startPending(Pending{.signingKey = *externalSigningKey, .generated = std::nullopt}));
    }

    auto const secret = generateSecretKey(keyType, randomSeed());
    return strHex(startPending(
        Pending{
            .signingKey = derivePublicKey(keyType, secret),
            .generated = GeneratedKey{.keyType = keyType, .secretKey = secret},
        }));
}

Blob
SigningKeys::startPending(Pending const& pending)
{
    if (revoked_)
        Throw<std::runtime_error>(kRevokedError);
    if (tokenSequence_ >= std::numeric_limits<std::uint32_t>::max() - 1)
        Throw<std::runtime_error>(kExhaustedError);
    // A server keeps the highest sequence it has seen, so a token below the
    // stored manifest would be stale.
    if (auto const stored = storedManifest(); stored && stored->sequence > tokenSequence_)
    {
        Throw<std::runtime_error>(
            "The stored manifest has sequence " + std::to_string(stored->sequence) +
            ", above token_sequence " + std::to_string(tokenSequence_) +
            "; a server would reject the next token as stale");
    }

    pending_ = pending;
    return signingData(partialManifest(tokenSequence_ + 1, pending.signingKey));
}

SigningKeys::Finished
SigningKeys::finishToken(Blob const& masterSig, std::optional<Blob> const& signingSig)
{
    if (revoked_)
        Throw<std::runtime_error>(kRevokedError);
    if (!pending_)
        Throw<std::runtime_error>("No pending token to finish");

    auto const pending = *pending_;
    std::optional<SecretKey> secret;
    if (pending.generated)
        secret = pending.generated->secretKey;
    return Finished{.manifest = finishPending(pending, masterSig, signingSig), .secret = secret};
}

std::string
SigningKeys::finishPending(
    Pending const& pending,
    Blob const& masterSig,
    std::optional<Blob> const& signingSig)
{
    STObject st = partialManifest(tokenSequence_ + 1, pending.signingKey);
    if (auto const& generated = pending.generated)
    {
        if (signingSig)
        {
            Throw<std::runtime_error>(
                "The pending token's signing key is in this key file; pass one signature");
        }
        xrpl::sign(st, HashPrefix::Manifest, generated->keyType, generated->secretKey);
    }
    else
    {
        if (!signingSig)
        {
            Throw<std::runtime_error>(
                "The pending token's signing key is external; pass its signature too");
        }
        st[sfSignature] = makeSlice(*signingSig);
    }
    st[sfMasterSignature] = makeSlice(masterSig);

    storeManifest(st, Revoked::No);
    ++tokenSequence_;
    pending_.reset();

    return base64Encode(manifest_.data(), manifest_.size());
}

ValidatorToken
SigningKeys::createToken(KeyType keyType)
{
    if (!keys_.secretKey)
        Throw<std::runtime_error>("This key file cannot be used to sign tokens.");
    // Making a token would replace the pending one, discarding what its signer holds.
    if (pending_)
        Throw<std::runtime_error>(kPendingError);

    auto const secret = generateSecretKey(keyType, randomSeed());
    Pending const pending{
        .signingKey = derivePublicKey(keyType, secret),
        .generated = GeneratedKey{.keyType = keyType, .secretKey = secret},
    };
    auto const data = startPending(pending);
    return ValidatorToken{
        .manifest = finishPending(pending, masterSign(makeSlice(data)), std::nullopt),
        .validationSecret = secret,
    };
}

std::string
SigningKeys::startRevoke() const
{
    return strHex(signingData(partialRevocation()));
}

std::string
SigningKeys::finishRevoke(Blob const& masterSig)
{
    STObject st = partialRevocation();
    st[sfMasterSignature] = makeSlice(masterSig);

    storeManifest(st, Revoked::Yes);
    pending_.reset();

    return base64Encode(manifest_.data(), manifest_.size());
}

std::string
SigningKeys::revoke()
{
    if (!keys_.secretKey)
    {
        Throw<std::runtime_error>(
            "This key file cannot sign a revocation: the master key is external; use "
            "start_revoke_keys and finish_revoke_keys.");
    }

    return finishRevoke(masterSign(makeSlice(signingData(partialRevocation()))));
}

Blob
SigningKeys::masterSign(Slice const& data) const
{
    if (!keys_.secretKey)
        Throw<std::runtime_error>(kNoSecretError);

    auto const sig = xrpl::sign(keys_.publicKey, *keys_.secretKey, data);
    return Blob(sig.begin(), sig.end());
}

std::string
SigningKeys::sign(std::string const& data) const
{
    return strHex(masterSign(makeSlice(data)));
}

std::string
SigningKeys::signHex(std::string data) const
{
    boost::algorithm::trim(data);
    if (data.empty())
        Throw<std::runtime_error>("Syntax error: Must specify data string to sign");
    auto const blob = strUnHex(data);
    if (!blob)
        Throw<std::runtime_error>("Could not decode hex string: " + data);
    return strHex(masterSign(makeSlice(*blob)));
}

std::string
SigningKeys::attestationData() const
{
    return "[domain-attestation-blob:" + domain_ + ":" +
        toBase58(TokenType::NodePublic, keys_.publicKey) + "]";
}

void
SigningKeys::setDomain(std::string d)
{
    if (pending_)
    {
        Throw<std::runtime_error>(
            "A token is pending: finish it with finish_token before changing the domain");
    }
    if (!d.empty() && !isProperlyFormedTomlDomain(d))
    {
        Throw<std::runtime_error>(
            "The domain field must use the '[host.][subdomain.]domain.tld' format");
    }

    domain_ = std::move(d);
}

}  // namespace xrpl::tools
