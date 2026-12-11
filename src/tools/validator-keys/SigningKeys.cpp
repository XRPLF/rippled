#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/contract.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/detail/shrincs.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <boost/algorithm/string.hpp>

#include <rs_shrincs_cxxbridge/lib.h>
#include <sys/stat.h>
#include <tools/validator-keys/OwnerOnlyFile.h>
#include <tools/validator-keys/ShrincsState.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace xrpl {

namespace {

// Key files are small; anything larger is not one. A uov master key's file holds its
// 46,593 byte key form in hex, about 93 KB, and each token adds its signing key to
// previous_signing_keys, about 1,800 characters for a dilithium key.
constexpr std::size_t kMaxKeyFileBytes = 1024 * 1024;

// The role tag of a SHRINCS validator master key (plan shrincs-drill, decision 5).
constexpr std::string_view kShrincsMasterTag = "XRPL SHRINCS validator master";
// The size of a SHRINCS seed: the first bytes of a SHRINCS secret key.
constexpr std::size_t kShrincsSeedSize = 48;
// The size of a stateless signature, the largest SHRINCS signature.
constexpr std::size_t kShrincsMaxSignatureSize = 5777;

// A new secret of @p type. A uov seed is 32 random bytes, and a dilithium, falcon or
// sphincs key is drawn from its scheme's full key generation input; a seed would give
// each only 128 bits. A shrincs master key has the tree of kShrincsMasterStructure.
SecretKey
newSecretKey(KeyType type)
{
    if (type == KeyType::UOV)
        return randomSecretKey();
    if (type == KeyType::Dilithium || type == KeyType::Falcon || type == KeyType::Sphincs)
        return randomKeyPair(type).second;
    if (type == KeyType::Shrincs)
        return shrincsMasterSecretKey(randomSeed());
    return generateKeyPair(type, randomSeed()).second;
}

// A new secret of a token's signing key of @p type: newSecretKey, except a
// shrincs signing key, whose tree has depth 0, so it signs only stateless and
// needs no counter.
SecretKey
newTokenSecretKey(KeyType type)
{
    if (type == KeyType::Shrincs)
        return generateValidatorSecretKey(type, randomSeed());
    return newSecretKey(type);
}

// The validator reference a PublicKey holds for a uov key form.
PublicKey
uovReference(Blob const& form)
{
    return PublicKey(makeSlice(pq::makeValidatorReference(makeSlice(form))));
}

// A secret as the key file stores it: a uov seed in hex, like its public key,
// and every other secret in base58.
std::string
secretText(KeyType type, SecretKey const& secret)
{
    if (type == KeyType::UOV)
        return strHex(secret);
    return toBase58(TokenType::NodePrivate, secret);
}

// A secret secretText wrote, of the size of a @p type secret key.
std::optional<SecretKey>
parseSecretText(KeyType type, std::string const& text)
{
    if (type != KeyType::UOV)
    {
        auto secret = parseBase58<SecretKey>(TokenType::NodePrivate, text);
        auto size = SecretKey::kSize;
        if (type == KeyType::Dilithium)
            size = SecretKey::kDilithiumSize;
        else if (type == KeyType::Falcon)
            size = SecretKey::kFalconSize;
        else if (type == KeyType::Shrincs)
            size = SecretKey::kShrincsSize;
        else if (type == KeyType::Sphincs)
            size = SecretKey::kSphincsSize;
        if (!secret || secret->size() != size)
            return std::nullopt;
        return secret;
    }
    auto const bytes = strUnHex(text);
    if (!bytes || bytes->size() != pq::kSeedBytes)
        return std::nullopt;
    return SecretKey(makeSlice(*bytes));
}

// A key keyText wrote.
std::optional<PublicKey>
parseKeyText(std::string const& text)
{
    if (auto const key = parseBase58<PublicKey>(TokenType::NodePublic, text))
        return key;
    auto const bytes = strUnHex(text);
    if (!bytes || !pq::isValidatorReference(makeSlice(*bytes)))
        return std::nullopt;
    return PublicKey(makeSlice(*bytes));
}

// The mode of each directory created for a key file: rwx for the owner only.
constexpr int kOwnerOnlyDirectory = 0700;

char const* const kRevokedError = "Validator keys have been revoked.";
char const* const kExhaustedError =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";
char const* const kNoSecretError = "This key file cannot be used to sign.";
char const* const kBadManifestError = "Manifest is not properly signed";
char const* const kPendingError =
    "A token is pending: finish it with finish_token before starting another";
// A server refuses a manifest whose uov master key signs for a secp256k1 or ed25519 key.
char const* const kUovMasterError = "A uov master key signs only for a uov signing key";

}  // namespace

SecretKey
shrincsMasterSecretKey(Seed const& seed)
{
    return detail::shrincsSecretKey(kShrincsMasterTag, seed, kShrincsMasterStructure);
}

tools::ShrincsKey
shrincsKeyOf(PublicKey const& key)
{
    if (publicKeyType(key) != KeyType::Shrincs)
        throw std::invalid_argument("not a SHRINCS key");
    tools::ShrincsKey out{};
    std::memcpy(out.data(), key.data() + 1, out.size());
    return out;
}

Blob
uovKeyForm(SecretKey const& seed)
{
    auto form = pq::publicKeyFromSeed(pq::KeyType::UovIp, Slice(seed.data(), seed.size()));
    if (!form)
        throw std::runtime_error("A uov secret key is a 32 byte seed");
    return std::move(*form);
}

PublicKey
publicKeyOf(KeyType type, SecretKey const& secret)
{
    if (type == KeyType::UOV)
        return uovReference(uovKeyForm(secret));
    return derivePublicKey(type, secret);
}

Blob
signAs(KeyType type, SecretKey const& secret, Slice const& data)
{
    if (type == KeyType::UOV)
    {
        auto sig = pq::sign(pq::KeyType::UovIp, Slice(secret.data(), secret.size()), data);
        if (!sig)
            throw std::runtime_error("A uov secret key is a 32 byte seed");
        return std::move(*sig);
    }
    auto const sig = xrpl::sign(type, secret, data);
    return Blob(sig.begin(), sig.end());
}

bool
verifyBySigningKey(Manifest const& m, Slice const& data, Slice const& sig)
{
    if (!m.signingKey)
        return false;
    if (m.signingKeyForm)
        return pq::verify(makeSlice(*m.signingKeyForm), data, sig);
    return verify(*m.signingKey, data, sig);
}

std::string
keyText(PublicKey const& key)
{
    if (publicKeyType(key) == KeyType::UOV)
        return strHex(key);
    return toBase58(TokenType::NodePublic, key);
}

SigningKeys::Keys::Keys(KeyType type, SecretKey const& secret)
    : publicKey(publicKeyOf(type, secret)), secretKey(secret)
{
    if (type == KeyType::UOV)
        keyForm = uovKeyForm(secret);
}

bool
sameSecret(SecretKey const& a, SecretKey const& b)
{
    return std::equal(a.begin(), a.end(), b.begin());
}

std::string
tokenToBase64(ValidatorToken const& token)
{
    json::Value jv;
    // Only a SHRINCS secret key is this size.
    if (token.validationSecret.size() == SecretKey::kShrincsSize)
    {
        jv["validation_secret_key"] =
            strHex(token.validationSecret.data(), token.validationSecret.data() + kShrincsSeedSize);
    }
    else
    {
        jv["validation_secret_key"] = strHex(token.validationSecret);
    }
    jv["manifest"] = token.manifest;

    return base64Encode(to_string(jv));
}

SigningKeys::SigningKeys(KeyType const& keyType) : SigningKeys(keyType, newSecretKey(keyType), 0)
{
}

SigningKeys::SigningKeys(
    KeyType const& keyType,
    SecretKey const& secretKey,
    std::uint32_t tokenSequence,
    bool revoked)
    : keyType_(keyType)
    , keys_(keyType_, secretKey)
    , tokenSequence_(tokenSequence)
    , revoked_(revoked)
{
}

SigningKeys::SigningKeys(
    KeyType const& keyType,
    PublicKey const& publicKey,
    std::uint32_t tokenSequence,
    bool revoked)
    : keyType_(keyType), keys_(publicKey), tokenSequence_(tokenSequence), revoked_(revoked)
{
}

void
SigningKeys::useShrincsState(std::optional<std::filesystem::path> dir, std::ostream& notes)
{
    shrincsState_ = std::move(dir);
    shrincsNotes_ = &notes;
}

bool
SigningKeys::operator==(SigningKeys const& rhs) const
{
    if (keyType_ != rhs.keyType_ || keys_.publicKey != rhs.keys_.publicKey ||
        keys_.secretKey.has_value() != rhs.keys_.secretKey.has_value() ||
        tokenSequence_ != rhs.tokenSequence_ || revoked_ != rhs.revoked_ ||
        domain_ != rhs.domain_ || manifest_ != rhs.manifest_ ||
        previousSigningKeys_ != rhs.previousSigningKeys_ ||
        pending_.has_value() != rhs.pending_.has_value())
        return false;
    if (!pending_)
        return true;
    return pending_->signingKey == rhs.pending_->signingKey &&
        pending_->generated.has_value() == rhs.pending_->generated.has_value();
}

SigningKeys
SigningKeys::makeSigningKeys(std::filesystem::path const& keyFile)
{
    std::error_code ec;
    auto const text = getFileContents(ec, keyFile, kMaxKeyFileBytes);
    if (ec)
        throw std::runtime_error("Failed to open key file: " + keyFile.string());

    json::Reader reader;
    json::Value jKeys;
    if (!reader.parse(text, jKeys) || !jKeys.isObject())
        throw std::runtime_error("Unable to parse json key file: " + keyFile.string());

    static constexpr std::array<char const*, 4> kRequiredFields{
        {"key_type", "secret_key", "token_sequence", "revoked"},
    };

    for (auto const* field : kRequiredFields)
    {
        if (!jKeys.isMember(field))
        {
            throw std::runtime_error(
                "Key file '" + keyFile.string() + "' is missing \"" + field + "\" field");
        }
    }

    // The value is not repeated: it may be a secret.
    auto const invalidField = [&keyFile](std::string const& field) {
        return std::runtime_error(
            "Key file '" + keyFile.string() + "' contains invalid \"" + field + "\" field");
    };

    auto const keyType = keyTypeFromString(jKeys["key_type"].asString());
    if (!keyType)
        throw invalidField("key_type");

    if (!jKeys["token_sequence"].isIntegral() || jKeys["token_sequence"].isBool() ||
        (jKeys["token_sequence"].isInt() && jKeys["token_sequence"].asInt() < 0))
        throw invalidField("token_sequence");
    auto const tokenSequence = jKeys["token_sequence"].asUInt();

    if (!jKeys["revoked"].isBool())
        throw invalidField("revoked");
    auto const revoked = jKeys["revoked"].asBool();

    auto keys = [&] {
        if (jKeys["secret_key"].asString() == "external")
        {
            if (!jKeys.isMember("public_key"))
            {
                throw std::runtime_error(
                    "Key file '" + keyFile.string() + "' is missing \"public_key\" field");
            }
            auto const pubKey =
                parseBase58<PublicKey>(TokenType::NodePublic, jKeys["public_key"].asString());
            if (!pubKey)
                throw invalidField("public_key");
            if (publicKeyType(*pubKey) != keyType)
            {
                throw std::runtime_error(
                    "Key file '" + keyFile.string() +
                    R"(' has a "key_type" that does not match "public_key")");
            }
            return SigningKeys(*keyType, *pubKey, tokenSequence, revoked);
        }
        auto const secret = parseSecretText(*keyType, jKeys["secret_key"].asString());
        if (!secret)
            throw invalidField("secret_key");
        return SigningKeys(*keyType, *secret, tokenSequence, revoked);
    }();

    if (jKeys.isMember("domain"))
    {
        if (!jKeys["domain"].isString())
            throw invalidField("domain");
        keys.domain(jKeys["domain"].asString());
    }

    if (jKeys.isMember("manifest"))
    {
        if (!jKeys["manifest"].isString())
            throw invalidField("manifest");
        auto bytes = strUnHex(jKeys["manifest"].asString());
        if (!bytes || bytes->empty())
            throw invalidField("manifest");
        keys.manifest_ = std::move(*bytes);
        keys.checkManifest();
    }

    if (jKeys.isMember("previous_signing_keys"))
    {
        auto const& previous = jKeys["previous_signing_keys"];
        if (!previous.isArray())
            throw invalidField("previous_signing_keys");
        for (auto const& key : previous)
        {
            auto const signingKey = key.isString() ? parseKeyText(key.asString()) : std::nullopt;
            if (!signingKey)
                throw invalidField("previous_signing_keys");
            keys.previousSigningKeys_.push_back(*signingKey);
        }
    }

    bool const hasSecret = jKeys.isMember("pending_token_secret");
    bool const hasSigningKey = jKeys.isMember("pending_signing_key");
    if (hasSecret || hasSigningKey)
    {
        if (hasSecret && hasSigningKey)
        {
            throw std::runtime_error(
                "Key file '" + keyFile.string() +
                R"(' has both "pending_token_secret" and "pending_signing_key")");
        }
        if (hasSecret)
        {
            if (!jKeys.isMember("pending_key_type"))
            {
                throw std::runtime_error(
                    "Key file '" + keyFile.string() + "' is missing \"pending_key_type\" field");
            }
            auto const pendingKeyType = keyTypeFromString(jKeys["pending_key_type"].asString());
            if (!pendingKeyType)
                throw invalidField("pending_key_type");
            if (!jKeys["pending_token_secret"].isString())
                throw invalidField("pending_token_secret");
            auto const secret =
                parseSecretText(*pendingKeyType, jKeys["pending_token_secret"].asString());
            if (!secret)
                throw invalidField("pending_token_secret");
            keys.pending_ = Pending{
                .signingKey = publicKeyOf(*pendingKeyType, *secret),
                .generated = GeneratedKey{.keyType = *pendingKeyType, .secretKey = *secret},
            };
        }
        else
        {
            if (!jKeys["pending_signing_key"].isString())
                throw invalidField("pending_signing_key");
            auto const signingKey = parseKeyText(jKeys["pending_signing_key"].asString());
            if (!signingKey)
                throw invalidField("pending_signing_key");
            keys.pending_ = Pending{.signingKey = *signingKey, .generated = std::nullopt};
        }
    }

    return keys;
}

void
SigningKeys::writeToFile(std::filesystem::path const& keyFile, OwnerOnlyFile::Existing existing)
    const
{
    namespace fs = std::filesystem;

    json::Value jv;
    jv["key_type"] = to_string(keyType_);
    if (keys_.keyForm)
    {
        // A uov key has no base58 form; a server names it by its reference.
        jv["public_key"] = strHex(*keys_.keyForm);
        jv["reference"] = strHex(keys_.publicKey);
    }
    else
    {
        jv["public_key"] = toBase58(TokenType::NodePublic, keys_.publicKey);
    }
    if (keys_.secretKey)
    {
        jv["secret_key"] = secretText(keyType_, *keys_.secretKey);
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
    if (!previousSigningKeys_.empty())
    {
        json::Value previous(json::ValueType::Array);
        for (auto const& key : previousSigningKeys_)
            previous.append(keyText(key));
        jv["previous_signing_keys"] = previous;
    }
    if (pending_)
    {
        if (auto const& generated = pending_->generated)
        {
            jv["pending_key_type"] = to_string(generated->keyType);
            jv["pending_token_secret"] = secretText(generated->keyType, generated->secretKey);
        }
        else
        {
            jv["pending_signing_key"] = keyText(pending_->signingKey);
        }
    }

    auto const text = jv.toStyledString();
    if (text.size() > kMaxKeyFileBytes)
    {
        throw std::runtime_error(
            "Key file '" + keyFile.string() + "' would be larger than " +
            std::to_string(kMaxKeyFileBytes) +
            " bytes, which this tool cannot read back: revoke these keys and create new ones.");
    }

    if (auto const parent = keyFile.parent_path(); !parent.empty())
    {
        // Each missing directory is made owner-only by mkdir itself; existing ones stay as
        // they are.
        fs::path made;
        for (auto const& component : parent)
        {
            made /= component;
            if (::mkdir(made.c_str(), kOwnerOnlyDirectory) != 0 && errno != EEXIST)
                throw std::runtime_error("Cannot create directory: " + parent.string());
        }
        std::error_code ec;
        if (!fs::is_directory(parent, ec))
            throw std::runtime_error("Cannot create directory: " + parent.string());
    }

    OwnerOnlyFile file(keyFile, "key file", existing);
    file.write(text);
    file.commit();
}

STObject
SigningKeys::partialManifest(std::uint32_t sequence, Pending const& pending) const
{
    auto st = makeManifestFields(keys_.publicKey, pending.signingKey, sequence, domain_);
    // A manifest carries a uov key's key form, not the reference a PublicKey holds.
    if (keys_.keyForm)
        st[sfPublicKey] = makeSlice(*keys_.keyForm);
    if (pending.generated && pending.generated->keyType == KeyType::UOV)
        st[sfSigningPubKey] = makeSlice(uovKeyForm(pending.generated->secretKey));
    return st;
}

STObject
SigningKeys::partialRevocation() const
{
    auto st = makeRevocationFields(keys_.publicKey);
    if (keys_.keyForm)
        st[sfPublicKey] = makeSlice(*keys_.keyForm);
    return st;
}

void
SigningKeys::checkManifest() const
{
    auto const m = deserializeManifest(manifest_);
    if (!m || !m->verify() || m->masterKey != keys_.publicKey || m->revoked() != revoked_)
        throw std::runtime_error(kBadManifestError);
}

void
SigningKeys::storeManifest(STObject const& st)
{
    Serializer s;
    st.add(s);
    auto const previous = std::exchange(manifest_, std::vector<std::uint8_t>(s.begin(), s.end()));
    try
    {
        checkManifest();
    }
    catch (std::runtime_error const&)
    {
        manifest_ = previous;
        throw;
    }
}

std::optional<Manifest>
SigningKeys::storedManifest() const
{
    if (manifest_.empty())
        return std::nullopt;
    return deserializeManifest(manifest_);
}

std::string
SigningKeys::startToken(KeyType const& keyType, std::optional<PublicKey> const& externalSigningKey)
{
    if (externalSigningKey && *externalSigningKey == keys_.publicKey)
        throw std::runtime_error("The signing key must differ from the master key");
    // A manifest carries a uov signing key's key form, which its reference does not give.
    if (externalSigningKey && publicKeyType(*externalSigningKey) == KeyType::UOV)
        throw std::runtime_error("An external signing key cannot be uov");
    // ManifestCache::applyManifest looks the signing key up before it erases
    // the previous manifest's entry, so a reused one is BadEphemeralKey.
    if (auto const stored = storedManifest();
        externalSigningKey && stored && stored->signingKey == *externalSigningKey)
    {
        throw std::runtime_error(
            "The signing key is the current manifest's; a server rejects a manifest that "
            "reuses it");
    }
    if (externalSigningKey &&
        std::ranges::find(previousSigningKeys_, *externalSigningKey) != previousSigningKeys_.end())
    {
        throw std::runtime_error(
            "The signing key was used by an earlier manifest; a rotated-out key is not used "
            "again");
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
            throw std::runtime_error(kPendingError);
        auto const pending = *pending_;
        return strHex(startPending(pending));
    }

    if (externalSigningKey)
    {
        return strHex(
            startPending(Pending{.signingKey = *externalSigningKey, .generated = std::nullopt}));
    }

    auto const secret = newTokenSecretKey(keyType);
    return strHex(startPending(
        Pending{
            .signingKey = publicKeyOf(keyType, secret),
            .generated = GeneratedKey{.keyType = keyType, .secretKey = secret},
        }));
}

Blob
SigningKeys::startPending(Pending const& pending)
{
    if (revoked_)
        throw std::runtime_error(kRevokedError);
    if (tokenSequence_ >= std::numeric_limits<std::uint32_t>::max() - 1)
        throw std::runtime_error(kExhaustedError);
    if (keyType_ == KeyType::UOV && publicKeyType(pending.signingKey) != KeyType::UOV)
        throw std::runtime_error(kUovMasterError);
    // A server keeps the highest sequence it has seen, so a token below the
    // stored manifest would be stale.
    if (auto const stored = storedManifest(); stored && stored->sequence > tokenSequence_)
    {
        throw std::runtime_error(
            "The stored manifest has sequence " + std::to_string(stored->sequence) +
            ", above token_sequence " + std::to_string(tokenSequence_) +
            "; a server would reject the next token as stale");
    }

    pending_ = pending;
    return manifestSigningData(partialManifest(tokenSequence_ + 1, pending));
}

SigningKeys::Finished
SigningKeys::finishToken(Blob const& masterSig, std::optional<Blob> const& signingSig)
{
    if (revoked_)
        throw std::runtime_error(kRevokedError);
    if (!pending_)
        throw std::runtime_error("No pending token to finish");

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
    STObject st = partialManifest(tokenSequence_ + 1, pending);
    if (auto const& generated = pending.generated)
    {
        if (signingSig)
        {
            throw std::runtime_error(
                "The pending token's signing key is in this key file; pass one signature");
        }
        st[sfSignature] = makeSlice(
            signAs(generated->keyType, generated->secretKey, makeSlice(manifestSigningData(st))));
    }
    else
    {
        if (!signingSig)
        {
            throw std::runtime_error(
                "The pending token's signing key is external; pass its signature too");
        }
        st[sfSignature] = makeSlice(*signingSig);
    }
    st[sfMasterSignature] = makeSlice(masterSig);

    // The stored manifest's signing key is rotated out by this one.
    auto const stored = storedManifest();
    storeManifest(st);
    if (stored && stored->signingKey)
        previousSigningKeys_.push_back(*stored->signingKey);
    ++tokenSequence_;
    pending_.reset();

    return base64Encode(manifest_.data(), manifest_.size());
}

ValidatorToken
SigningKeys::createToken(KeyType const& keyType)
{
    if (!keys_.secretKey)
        throw std::runtime_error("This key file cannot be used to sign tokens.");
    // Making a token would replace the pending one, discarding what its signer holds.
    if (pending_)
        throw std::runtime_error(kPendingError);

    auto const secret = newTokenSecretKey(keyType);
    Pending const pending{
        .signingKey = publicKeyOf(keyType, secret),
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
    return strHex(manifestSigningData(partialRevocation()));
}

std::string
SigningKeys::finishRevoke(Blob const& masterSig)
{
    STObject st = partialRevocation();
    st[sfMasterSignature] = makeSlice(masterSig);

    auto const wasRevoked = std::exchange(revoked_, true);
    try
    {
        storeManifest(st);
    }
    catch (std::runtime_error const&)
    {
        revoked_ = wasRevoked;
        throw;
    }
    pending_.reset();

    return base64Encode(manifest_.data(), manifest_.size());
}

std::string
SigningKeys::revoke()
{
    if (!keys_.secretKey)
    {
        throw std::runtime_error(
            "This key file cannot sign a revocation: the master key is external; use "
            "start_revoke_keys and finish_revoke_keys.");
    }

    return finishRevoke(masterSign(makeSlice(manifestSigningData(partialRevocation()))));
}

Blob
SigningKeys::masterSign(Slice const& data) const
{
    if (!keys_.secretKey)
        throw std::runtime_error(kNoSecretError);
    if (keyType_ == KeyType::Shrincs)
        return shrincsMasterSign(data);

    return signAs(keyType_, *keys_.secretKey, data);
}

Blob
SigningKeys::shrincsMasterSign(Slice const& data) const
{
    auto const lease = shrincsState_
        ? tools::takeShrincsCounter(
              *shrincsState_, shrincsKeyOf(keys_.publicKey), kShrincsMasterStructure)
        : tools::ShrincsLease{-1, std::nullopt, "no counter directory given"};
    Blob sig;
    if (auto const counter = lease.counter())
    {
        // The message is the SHA512-Half of the data, as xrpld signs and
        // verifies a SHRINCS message signature.
        auto const digest = sha512Half(data);
        sig.resize(kShrincsMaxSignatureSize);
        auto const size = rs::shrincs::sign_stateful(
            {digest.data(), digest.size()},
            {keys_.secretKey->data(), keys_.secretKey->size()},
            *counter,
            {sig.data(), sig.size()});
        // The counter is below the budget, so it selects a leaf.
        if (size == 0)                                        // LCOV_EXCL_LINE
            logicError("SHRINCS stateful signature failed");  // LCOV_EXCL_LINE
        sig.resize(size);
    }
    else
    {
        sig = signAs(keyType_, *keys_.secretKey, data);
    }
    if (shrincsNotes_ != nullptr)
    {
        *shrincsNotes_ << "SHRINCS master signature: "
                       << lease.describe(tools::shrincsBudget(kShrincsMasterStructure)) << "\n";
    }
    return sig;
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
        throw std::runtime_error("Syntax error: Must specify data string to sign");
    auto const blob = strUnHex(data);
    if (!blob)
        throw std::runtime_error("Could not decode hex string: " + data);
    return strHex(masterSign(makeSlice(*blob)));
}

std::string
SigningKeys::attestationData() const
{
    return "[domain-attestation-blob:" + domain_ + ":" + keyText(keys_.publicKey) + "]";
}

void
SigningKeys::domain(std::string d)
{
    if (pending_)
    {
        throw std::runtime_error(
            "A token is pending: finish it with finish_token before changing the domain");
    }
    if (!d.empty() && !isProperlyFormedTomlDomain(d))
    {
        throw std::runtime_error(
            "The domain field must use the '[host.][subdomain.]domain.tld' format");
    }

    domain_ = std::move(d);
}

}  // namespace xrpl
