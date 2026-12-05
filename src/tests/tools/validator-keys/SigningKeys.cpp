#include <tools/validator-keys/SigningKeys.h>

#include <tools/validator-keys/Files.h>

#include <xrpl/basics/Blob.h>
#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/StringUtilities.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_forwards.h>
#include <xrpl/json/json_reader.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <Fixtures.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr std::array<KeyType, 2> kKeyTypes{{KeyType::Ed25519, KeyType::Secp256k1}};
constexpr std::uint32_t kMaxSequence = std::numeric_limits<std::uint32_t>::max();

// The order n of the secp256k1 group, big-endian.
constexpr std::array<std::uint8_t, 32> kSecp256k1Order{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
    0xBA, 0xAE, 0xDC, 0xE6, 0xAF, 0x48, 0xA0, 0x3B, 0xBF, 0xD2, 0x5E, 0x8C, 0xD0, 0x36, 0x41, 0x41,
};

constexpr std::string_view kBadManifest = "Manifest is not properly signed";
constexpr std::string_view kRevoked = "Validator keys have been revoked.";
constexpr std::string_view kExhausted =
    "Maximum number of tokens have already been generated.\n"
    "Revoke validator keys if previous token has been compromised.";

struct SigningKeysTest : ::testing::Test
{
    TempDir dir;
    std::filesystem::path keyFile{dir.file("validator_keys.json")};

    void
    writeKeyFile(json::Value const& jv) const
    {
        writeFile(keyFile, jv.toStyledString());
    }

    [[nodiscard]] std::string
    loadError(json::Value const& jv) const
    {
        writeKeyFile(jv);
        return errorOf([&] { std::ignore = loadKeyFile(keyFile); });
    }

    [[nodiscard]] json::Value
    keyFileJson() const
    {
        json::Reader reader;
        json::Value jv;
        reader.parse(readFile(keyFile), jv);
        return jv;
    }

    [[nodiscard]] std::string
    invalidField(std::string const& field) const
    {
        return "Key file '" + keyFile.string() + "' contains invalid \"" + field + "\" field";
    }

    static json::Value
    baseKeyFile(SecretKey const& secret)
    {
        json::Value jv;
        jv["key_type"] = "ed25519";
        jv["secret_key"] = toBase58(TokenType::NodePrivate, secret);
        jv["token_sequence"] = 1;
        jv["revoked"] = false;
        return jv;
    }
};

// The manifest of a token or a revocation, parsed and checked against the
// master key that made it.
Manifest
manifestOf(std::string const& base64, SigningKeys const& keys)
{
    auto m = required(deserializeManifest(base64Decode(base64)));
    EXPECT_TRUE(m.verify());
    EXPECT_EQ(m.masterKey, keys.publicKey());
    return m;
}

// The DER secp256k1 signature @p sig with S replaced by n - S: a signature
// that verifies over the same bytes but is not fully canonical.
Blob
withHighS(Blob const& sig)
{
    // 30 <len> 02 <rlen> <R> 02 <slen> <S>, with S at most 33 bytes
    std::size_t const rLen = sig.at(3);
    std::size_t const sAt = 4 + rLen;
    std::size_t const sLen = sig.at(sAt + 1);
    std::size_t const used = std::min<std::size_t>(sLen, 32);
    std::array<std::uint8_t, 32> s{};
    std::copy(sig.begin() + sAt + 2 + (sLen - used), sig.begin() + sAt + 2 + sLen, s.end() - used);

    Blob high(32);
    int borrow = 0;
    for (std::size_t i = 32; i-- > 0;)
    {
        int const d = kSecp256k1Order.at(i) - s.at(i) - borrow;
        borrow = d < 0 ? 1 : 0;
        high[i] = static_cast<std::uint8_t>(d + (borrow * 256));
    }
    // n - S is above n / 2, so its first byte is never zero; DER needs a zero
    // byte before a first byte with the sign bit set.
    if ((high.front() & 0x80) != 0)
        high.insert(high.begin(), 0);

    Blob out{0x30, 0, 0x02, static_cast<std::uint8_t>(rLen)};
    out.insert(out.end(), sig.begin() + 4, sig.begin() + sAt);
    out.push_back(0x02);
    out.push_back(static_cast<std::uint8_t>(high.size()));
    out.insert(out.end(), high.begin(), high.end());
    out[1] = static_cast<std::uint8_t>(out.size() - 2);
    return out;
}

}  // namespace

TEST_F(SigningKeysTest, key_file_round_trip)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys const keys(keyType);
        saveKeyFile(keyFile, keys);
        EXPECT_TRUE(std::filesystem::exists(keyFile));
        EXPECT_FALSE(std::filesystem::exists(keyFile.string() + ".tmp"));
        auto const perms = std::filesystem::status(keyFile).permissions();
        EXPECT_EQ(
            perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all),
            std::filesystem::perms::none);
        EXPECT_EQ(keys.toJson(), loadKeyFile(keyFile).toJson());
    }

    // A token, a domain and a pending external token all survive the round trip
    SigningKeys keys(KeyType::Ed25519);
    keys.setDomain("validator.example.com");
    keys.createToken(KeyType::Secp256k1);
    SigningKeys const signer(KeyType::Ed25519);
    keys.startToken(KeyType::Ed25519, signer.publicKey());
    saveKeyFile(keyFile, keys);
    EXPECT_EQ(keys.toJson(), loadKeyFile(keyFile).toJson());

    // So does a pending token with a generated signing key
    SigningKeys other(KeyType::Secp256k1);
    SigningKeys const before = other;
    other.startToken(KeyType::Secp256k1);
    saveKeyFile(keyFile, other);
    EXPECT_EQ(other.toJson(), loadKeyFile(keyFile).toJson());
    EXPECT_NE(other.toJson(), keys.toJson());
    EXPECT_NE(other.toJson(), before.toJson());

    // The same master key with a pending token of the other kind
    SigningKeys external = before;
    external.startToken(KeyType::Secp256k1, signer.publicKey());
    EXPECT_NE(other.toJson(), external.toJson());
}

TEST_F(SigningKeysTest, ignores_previous_signing_keys)
{
    // A key file written by an earlier build of this tool still loads.
    auto jv = baseKeyFile(randomSecretKey());
    jv["previous_signing_keys"].append(
        toBase58(TokenType::NodePublic, derivePublicKey(KeyType::Ed25519, randomSecretKey())));
    writeKeyFile(jv);
    auto const keys = loadKeyFile(keyFile);
    EXPECT_FALSE(keys.toJson().isMember("previous_signing_keys"));
}

TEST_F(SigningKeysTest, key_file_fields)
{
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadKeyFile(keyFile); }),
        "Failed to open key file: " + keyFile.string());

    writeFile(keyFile, "{{}");
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadKeyFile(keyFile); }),
        "Unable to parse json key file: " + keyFile.string());

    // JSON that is not an object
    writeFile(keyFile, "[]");
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadKeyFile(keyFile); }),
        "Unable to parse json key file: " + keyFile.string());

    json::Value jv;
    jv["dummy"] = "field";
    for (auto const* field : {"key_type", "secret_key", "token_sequence", "revoked"})
    {
        EXPECT_EQ(
            loadError(jv),
            "Key file '" + keyFile.string() + "' is missing \"" + field + "\" field");
        jv[field] = "dummy";
    }
    EXPECT_EQ(loadError(jv), invalidField("key_type"));

    auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
    jv["key_type"] = "ed25519";
    EXPECT_EQ(loadError(jv), invalidField("token_sequence"));
    jv["token_sequence"] = -1;
    EXPECT_EQ(loadError(jv), invalidField("token_sequence"));
    jv["token_sequence"] = true;
    EXPECT_EQ(loadError(jv), invalidField("token_sequence"));
    jv["token_sequence"] = json::UInt(kMaxSequence);
    EXPECT_EQ(loadError(jv), invalidField("revoked"));
    jv["revoked"] = false;
    EXPECT_EQ(loadError(jv), invalidField("secret_key"));
    jv["secret_key"] = toBase58(TokenType::NodePrivate, kp.second);
    EXPECT_EQ(loadError(jv), "");

    // Optional fields with the wrong type or value
    for (auto const* field :
         {"domain", "manifest", "pending_token_secret", "pending_signing_key", "pending_key_type"})
    {
        auto bad = baseKeyFile(kp.second);
        bad[field] = 1;
        if (field == std::string("pending_key_type"))
        {
            bad["pending_token_secret"] = toBase58(TokenType::NodePrivate, kp.second);
        }
        else if (std::string(field).starts_with("pending_"))
        {
            bad["pending_key_type"] = "ed25519";
        }
        EXPECT_EQ(loadError(bad), invalidField(field)) << field;
    }
    // A JSON array has no text form, so it is an invalid text field
    for (auto const* field : {"key_type", "secret_key", "pending_key_type"})
    {
        auto bad = baseKeyFile(kp.second);
        bad[field] = json::Value(json::ValueType::Array);
        if (field == std::string("pending_key_type"))
        {
            bad["pending_token_secret"] = toBase58(TokenType::NodePrivate, kp.second);
        }
        EXPECT_EQ(loadError(bad), invalidField(field)) << field;
    }
    for (auto const* field : {"manifest", "pending_token_secret", "pending_signing_key"})
    {
        auto bad = baseKeyFile(kp.second);
        bad[field] = "not valid";
        bad["pending_key_type"] = "ed25519";
        EXPECT_EQ(loadError(bad), invalidField(field)) << field;
    }
    {
        auto bad = baseKeyFile(kp.second);
        bad["manifest"] = "";
        EXPECT_EQ(loadError(bad), invalidField("manifest"));
    }
    {
        auto bad = baseKeyFile(kp.second);
        bad["domain"] = "-bad.example";
        EXPECT_EQ(
            loadError(bad), "The domain field must use the '[host.][subdomain.]domain.tld' format");
    }
    {
        // Pending fields need a key type and exclude each other
        auto bad = baseKeyFile(kp.second);
        bad["pending_token_secret"] = toBase58(TokenType::NodePrivate, kp.second);
        EXPECT_EQ(
            loadError(bad),
            "Key file '" + keyFile.string() + "' is missing \"pending_key_type\" field");
        bad["pending_key_type"] = "dummy";
        EXPECT_EQ(loadError(bad), invalidField("pending_key_type"));
        bad["pending_key_type"] = "ed25519";
        bad["pending_signing_key"] = toBase58(TokenType::NodePublic, kp.first);
        EXPECT_EQ(
            loadError(bad),
            "Key file '" + keyFile.string() +
                "' has both \"pending_token_secret\" and \"pending_signing_key\"");
    }
}

TEST_F(SigningKeysTest, external_key_file_fields)
{
    auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
    json::Value jv;
    jv["key_type"] = "ed25519";
    jv["secret_key"] = "external";
    jv["token_sequence"] = 0;
    jv["revoked"] = false;
    EXPECT_EQ(loadError(jv), "Key file '" + keyFile.string() + "' is missing \"public_key\" field");
    jv["public_key"] = "dummy public";
    EXPECT_EQ(loadError(jv), invalidField("public_key"));
    jv["public_key"] = json::Value(json::ValueType::Array);
    EXPECT_EQ(loadError(jv), invalidField("public_key"));
    jv["public_key"] = toBase58(TokenType::NodePublic, kp.first);
    jv["key_type"] = "secp256k1";
    EXPECT_EQ(
        loadError(jv),
        "Key file '" + keyFile.string() +
            "' has a \"key_type\" that does not match \"public_key\"");
    jv["key_type"] = "ed25519";
    EXPECT_EQ(loadError(jv), "");

    auto const keys = loadKeyFile(keyFile);
    EXPECT_EQ(keys.toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(keys.publicKey(), kp.first);
    EXPECT_EQ(keys.toJson(), SigningKeys(kp.first).toJson());
}

TEST_F(SigningKeysTest, create_token)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys keys(keyType);
        std::uint32_t sequence = 0;
        for (auto const tokenKeyType : kKeyTypes)
        {
            auto const token = keys.createToken(tokenKeyType);
            auto const m = manifestOf(token.manifest, keys);
            EXPECT_EQ(m.sequence, ++sequence);
            EXPECT_EQ(keys.sequence(), sequence);
            ASSERT_TRUE(m.signingKey);
            EXPECT_EQ(
                required(m.signingKey), derivePublicKey(tokenKeyType, token.validationSecret));
            EXPECT_EQ(base64Encode(keys.manifest().data(), keys.manifest().size()), token.manifest);
        }
    }

    auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
    {
        SigningKeys keys(KeyType::Ed25519, kp.second, kMaxSequence - 1);
        EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Secp256k1); }), kExhausted);
    }
    {
        // A key migrated from a publisher whose manifests carried the list
        // sequence continues from that sequence.
        SigningKeys keys(KeyType::Ed25519, kp.second, 2026091301);
        auto const m = manifestOf(keys.createToken(KeyType::Ed25519).manifest, keys);
        EXPECT_EQ(m.sequence, 2026091302u);
    }
    {
        SigningKeys keys(KeyType::Ed25519);
        keys.revoke();
        EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Secp256k1); }), kRevoked);
    }
    {
        SigningKeys keys(kp.first);
        EXPECT_EQ(
            errorOf([&] { keys.createToken(KeyType::Secp256k1); }),
            "This key file cannot be used to sign tokens.");
        EXPECT_EQ(
            errorOf([&] { keys.revoke(); }),
            "This key file cannot sign a revocation: the master key is external; use "
            "start_revoke_keys and finish_revoke_keys.");
    }
}

TEST_F(SigningKeysTest, token_with_domain)
{
    SigningKeys keys(KeyType::Ed25519);
    keys.setDomain("validator.example.com");
    auto const m = manifestOf(keys.createToken(KeyType::Secp256k1).manifest, keys);
    EXPECT_EQ(m.domain, "validator.example.com");
    EXPECT_EQ(
        keys.attestationData(),
        "[domain-attestation-blob:validator.example.com:" +
            toBase58(TokenType::NodePublic, keys.publicKey()) + "]");

    for (auto const* bad : {"a.b", "-bad.example", "nodots"})
    {
        EXPECT_EQ(
            errorOf([&] { keys.setDomain(bad); }),
            "The domain field must use the '[host.][subdomain.]domain.tld' format")
            << bad;
    }
    keys.setDomain("");
    EXPECT_TRUE(keys.domain().empty());
}

TEST_F(SigningKeysTest, revoke)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys keys(keyType);
        auto const m = manifestOf(keys.revoke(), keys);
        EXPECT_TRUE(m.revoked());
        EXPECT_FALSE(m.signingKey);
        EXPECT_TRUE(keys.isRevoked());
        // Revoking again is allowed
        manifestOf(keys.revoke(), keys);
    }
}

TEST_F(SigningKeysTest, sign)
{
    std::map<KeyType, std::string> const expected{
        {
            KeyType::Ed25519,
            "2EE541D6825791BF5454C571D2B363EAB3F01C73159B1F"
            "237AC6D38663A82B9D5EAD262D5F776B916E68247A1F082090F3BAE7ABC939"
            "C8F29B0DC759FD712300",
        },
        {
            KeyType::Secp256k1,
            "3045022100F142C27BF83D8D4541C7A4E759DE64A672"
            "51A388A422DFDA6F4B470A2113ABC4022002DA56695F3A805F62B55E7CC8D5"
            "55438D64A229CD0B4BA2AE33402443B20409",
        },
    };

    std::string const data = "data to sign";
    for (auto const keyType : kKeyTypes)
    {
        auto const sk = generateSecretKey(keyType, generateSeed("test"));
        SigningKeys const keys(keyType, sk, 1);
        EXPECT_EQ(keys.sign(data), expected.at(keyType));
        EXPECT_EQ(keys.signHex(strHex(data)), expected.at(keyType));
        auto const sig = required(strUnHex(keys.sign(data)));
        EXPECT_TRUE(verify(keys.publicKey(), makeSlice(data), makeSlice(sig)));

        SigningKeys const external(derivePublicKey(keyType, sk));
        EXPECT_EQ(
            errorOf([&] { (void)external.sign(data); }), "This key file cannot be used to sign.");
        EXPECT_EQ(
            errorOf([&] { (void)external.signHex(strHex(data)); }),
            "This key file cannot be used to sign.");
    }
    SigningKeys const keys(KeyType::Ed25519);
    EXPECT_EQ(errorOf([&] { (void)keys.signHex("zz"); }), "Could not decode hex string: zz");
    EXPECT_EQ(
        errorOf([&] { (void)keys.signHex(" "); }),
        "Syntax error: Must specify data string to sign");
}

TEST_F(SigningKeysTest, external_master)
{
    for (auto const keyType : kKeyTypes)
    {
        // The signer stands in for the hardware holding the master key
        SigningKeys const signer(keyType);
        SigningKeys keys(signer.publicKey());
        std::uint32_t sequence = 0;

        for (auto const tokenKeyType : kKeyTypes)
        {
            auto const data = keys.startToken(tokenKeyType);
            saveKeyFile(keyFile, keys);
            auto fileKeys = loadKeyFile(keyFile);
            EXPECT_EQ(keys.toJson(), fileKeys.toJson());

            auto const finished = fileKeys.finishToken(required(strUnHex(signer.signHex(data))));
            ASSERT_TRUE(finished.secret);
            auto const m = manifestOf(finished.manifest, keys);
            EXPECT_EQ(m.sequence, ++sequence);
            EXPECT_EQ(fileKeys.sequence(), sequence);
            EXPECT_EQ(
                required(m.signingKey), derivePublicKey(tokenKeyType, required(finished.secret)));

            // A signature over other bytes does not finish the token
            EXPECT_EQ(
                errorOf([&] { keys.finishToken(required(strUnHex(signer.sign("foo")))); }),
                kBadManifest);
            EXPECT_EQ(
                errorOf(
                    [&] { keys.finishToken(required(strUnHex(signer.signHex(data))), Blob{}); }),
                "The pending token's signing key is in this key file; pass one signature");
            keys.finishToken(required(strUnHex(signer.signHex(data))));
        }

        // Nothing pending
        EXPECT_EQ(errorOf([&] { keys.finishToken(Blob{}); }), "No pending token to finish");

        // Revocation: the same bytes each time, so a signature can be kept and reused
        auto const revocation = keys.startRevoke();
        EXPECT_EQ(revocation, keys.startRevoke());
        EXPECT_EQ(
            errorOf([&] { keys.finishRevoke(required(strUnHex(signer.sign("foo")))); }),
            kBadManifest);
        EXPECT_FALSE(keys.isRevoked());
        auto const sig = required(strUnHex(signer.signHex(revocation)));
        manifestOf(keys.finishRevoke(sig), keys);
        EXPECT_TRUE(keys.isRevoked());
        manifestOf(keys.finishRevoke(sig), keys);

        EXPECT_EQ(errorOf([&] { keys.startToken(KeyType::Secp256k1); }), kRevoked);
        EXPECT_EQ(errorOf([&] { keys.finishToken(sig); }), kRevoked);
    }

    SigningKeys exhausted(SigningKeys(KeyType::Ed25519).publicKey(), kMaxSequence - 1);
    EXPECT_EQ(errorOf([&] { exhausted.startToken(KeyType::Secp256k1); }), kExhausted);
}

TEST_F(SigningKeysTest, external_signing_key)
{
    // The master key is in software here; the signing key is held elsewhere.
    SigningKeys const signer(KeyType::Ed25519);
    SigningKeys keys(KeyType::Ed25519);

    EXPECT_EQ(
        errorOf([&] { keys.startToken(KeyType::Ed25519, keys.publicKey()); }),
        "The signing key must differ from the master key");

    auto const data = keys.startToken(KeyType::Ed25519, signer.publicKey());
    saveKeyFile(keyFile, keys);
    auto fileKeys = loadKeyFile(keyFile);
    EXPECT_EQ(keys.toJson(), fileKeys.toJson());

    auto const masterSig = required(strUnHex(keys.signHex(data)));
    auto const signingSig = required(strUnHex(signer.signHex(data)));
    EXPECT_EQ(
        errorOf([&] { fileKeys.finishToken(masterSig); }),
        "The pending token's signing key is external; pass its signature too");
    EXPECT_EQ(errorOf([&] { fileKeys.finishToken(masterSig, masterSig); }), kBadManifest);

    auto const finished = fileKeys.finishToken(masterSig, signingSig);
    EXPECT_FALSE(finished.secret);
    auto const m = manifestOf(finished.manifest, keys);
    EXPECT_EQ(m.sequence, 1u);
    EXPECT_EQ(required(m.signingKey), signer.publicKey());
    EXPECT_EQ(fileKeys.sequence(), 1u);
    EXPECT_EQ(
        errorOf([&] { fileKeys.finishToken(masterSig, signingSig); }),
        "No pending token to finish");

    // The signing key the current manifest names is refused for the next
    // token: ManifestCache::applyManifest returns BadEphemeralKey for it
    EXPECT_EQ(
        errorOf([&] { fileKeys.startToken(KeyType::Ed25519, signer.publicKey()); }),
        "The signing key is the current manifest's; a server rejects a manifest that reuses it");
    EXPECT_EQ(fileKeys.sequence(), 1u);
    SigningKeys const next(KeyType::Ed25519);
    EXPECT_EQ(errorOf([&] { fileKeys.startToken(KeyType::Ed25519, next.publicKey()); }), "");
}

TEST_F(SigningKeysTest, pending_token_is_kept)
{
    SigningKeys const signer(KeyType::Ed25519);
    SigningKeys keys(KeyType::Ed25519);
    std::string const pendingError =
        "A token is pending: finish it with finish_token before starting another";

    // A generated signing key: the same key type gets the same bytes, through
    // the key file too, and another request is refused
    auto const data = keys.startToken(KeyType::Secp256k1);
    EXPECT_EQ(keys.startToken(KeyType::Secp256k1), data);
    saveKeyFile(keyFile, keys);
    auto fileKeys = loadKeyFile(keyFile);
    EXPECT_EQ(fileKeys.startToken(KeyType::Secp256k1), data);
    EXPECT_EQ(keys.toJson(), fileKeys.toJson());
    EXPECT_EQ(errorOf([&] { keys.startToken(KeyType::Ed25519); }), pendingError);
    EXPECT_EQ(
        errorOf([&] { keys.startToken(KeyType::Secp256k1, signer.publicKey()); }), pendingError);
    EXPECT_EQ(keys.toJson(), fileKeys.toJson());
    auto const finished = keys.finishToken(required(strUnHex(keys.signHex(data))));
    auto const m = manifestOf(finished.manifest, keys);
    EXPECT_EQ(m.sequence, 1u);
    EXPECT_EQ(
        required(m.signingKey), derivePublicKey(KeyType::Secp256k1, required(finished.secret)));

    // An external signing key: the same key gets the same bytes, whatever key
    // type the call names; another key or a generated key is refused
    auto const external = keys.startToken(KeyType::Ed25519, signer.publicKey());
    EXPECT_EQ(keys.startToken(KeyType::Secp256k1, signer.publicKey()), external);
    EXPECT_EQ(errorOf([&] { keys.startToken(KeyType::Ed25519); }), pendingError);
    EXPECT_EQ(
        errorOf(
            [&] { keys.startToken(KeyType::Ed25519, SigningKeys(KeyType::Ed25519).publicKey()); }),
        pendingError);
    // createToken would replace the pending token too, so it is refused
    EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Secp256k1); }), pendingError);
    EXPECT_EQ(keys.startToken(KeyType::Ed25519, signer.publicKey()), external);
    auto const masterSig = required(strUnHex(keys.signHex(external)));
    auto const signingSig = required(strUnHex(signer.signHex(external)));
    EXPECT_EQ(manifestOf(keys.finishToken(masterSig, signingSig).manifest, keys).sequence, 2u);
}

TEST_F(SigningKeysTest, stored_manifest_is_checked)
{
    SigningKeys keys(KeyType::Ed25519);
    keys.createToken(KeyType::Ed25519);
    saveKeyFile(keyFile, keys);
    auto const good = keyFileJson();
    EXPECT_EQ(loadError(good), "");

    // Hex that is not a manifest
    auto jv = good;
    jv["manifest"] = "00";
    EXPECT_EQ(loadError(jv), kBadManifest);

    // A token manifest on revoked keys
    jv = good;
    jv["revoked"] = true;
    EXPECT_EQ(loadError(jv), kBadManifest);

    // A revocation manifest on keys that are not revoked
    SigningKeys revoked(KeyType::Ed25519);
    revoked.revoke();
    jv = good;
    jv["manifest"] = strHex(makeSlice(revoked.manifest()));
    EXPECT_EQ(loadError(jv), kBadManifest);

    // A manifest of another key
    jv = good;
    jv["secret_key"] =
        toBase58(TokenType::NodePrivate, generateKeyPair(KeyType::Ed25519, randomSeed()).second);
    EXPECT_EQ(loadError(jv), kBadManifest);

    // A manifest above token_sequence loads, so the keys can still be revoked,
    // but makes no token: the next one would not be newer than it
    jv = good;
    jv["token_sequence"] = 0;
    EXPECT_EQ(loadError(jv), "");
    {
        auto loaded = loadKeyFile(keyFile);
        std::string const stale =
            "The stored manifest has sequence 1, above token_sequence 0; a server would reject "
            "the next token as stale";
        EXPECT_EQ(errorOf([&] { loaded.createToken(KeyType::Secp256k1); }), stale);
        EXPECT_EQ(errorOf([&] { loaded.startToken(KeyType::Secp256k1); }), stale);
        EXPECT_EQ(loaded.sequence(), 0u);
        EXPECT_TRUE(manifestOf(loaded.revoke(), loaded).revoked());
    }

    // A token_sequence above the manifest, as a migrated key file sets it,
    // continues from there
    jv = good;
    jv["token_sequence"] = 5;
    EXPECT_EQ(loadError(jv), "");
    {
        auto loaded = loadKeyFile(keyFile);
        EXPECT_EQ(manifestOf(loaded.createToken(KeyType::Secp256k1).manifest, loaded).sequence, 6u);
    }
}

TEST_F(SigningKeysTest, non_canonical_signature_refused)
{
    SigningKeys const signer(KeyType::Secp256k1);
    SigningKeys keys(signer.publicKey());
    auto const data = keys.startToken(KeyType::Secp256k1);
    auto const sig = required(strUnHex(signer.signHex(data)));
    auto const high = withHighS(sig);
    EXPECT_EQ(ecdsaCanonicality(makeSlice(high)), ECDSACanonicality::Canonical);

    EXPECT_EQ(errorOf([&] { keys.finishToken(high); }), kBadManifest);
    EXPECT_EQ(keys.sequence(), 0u);

    // The fully canonical signature it was made from finishes the token
    EXPECT_EQ(errorOf([&] { keys.finishToken(sig); }), "");
    EXPECT_EQ(keys.sequence(), 1u);
}

TEST_F(SigningKeysTest, revoke_discards_pending)
{
    SigningKeys const signer(KeyType::Ed25519);
    for (bool const externalSigningKey : {false, true})
    {
        SigningKeys keys(KeyType::Ed25519);
        if (externalSigningKey)
        {
            keys.startToken(KeyType::Ed25519, signer.publicKey());
        }
        else
        {
            keys.startToken(KeyType::Secp256k1);
        }
        keys.revoke();
        saveKeyFile(keyFile, keys);

        auto const jv = keyFileJson();
        EXPECT_TRUE(jv["revoked"].asBool()) << externalSigningKey;
        EXPECT_FALSE(jv.isMember("pending_token_secret")) << externalSigningKey;
        EXPECT_FALSE(jv.isMember("pending_signing_key")) << externalSigningKey;
    }
}

}  // namespace xrpl::tools::test
