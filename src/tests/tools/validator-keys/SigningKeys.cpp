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
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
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

    // The error loadKeyFile gives for a problem fromJson reports.
    [[nodiscard]] std::string
    inKeyFile(std::string_view problem) const
    {
        return "Key file '" + keyFile.string() + "': " + std::string(problem);
    }

    [[nodiscard]] std::string
    invalidField(std::string const& field) const
    {
        return "Key file '" + keyFile.string() + "': invalid \"" + field + "\" field";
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
        auto const perms = std::filesystem::status(keyFile).permissions();
        EXPECT_EQ(
            perms & (std::filesystem::perms::group_all | std::filesystem::perms::others_all),
            std::filesystem::perms::none);
        EXPECT_EQ(keys.toJson(), loadKeyFile(keyFile).toJson());
    }

    // A token and a domain survive the round trip
    SigningKeys keys(KeyType::Ed25519);
    keys.setDomain("validator.example.com");
    keys.createToken(KeyType::Secp256k1);
    saveKeyFile(keyFile, keys);
    EXPECT_EQ(keys.toJson(), loadKeyFile(keyFile).toJson());
}

TEST_F(SigningKeysTest, key_file_fields)
{
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadKeyFile(keyFile); }),
        "Failed to open file: " + keyFile.string() + ": " +
            std::generic_category().message(ENOENT));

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
            loadError(jv), "Key file '" + keyFile.string() + "': missing \"" + field + "\" field");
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
    for (auto const* field : {"domain", "manifest"})
    {
        auto bad = baseKeyFile(kp.second);
        bad[field] = 1;
        EXPECT_EQ(loadError(bad), invalidField(field)) << field;
    }
    // A JSON array has no text form, so it is an invalid text field
    for (auto const* field : {"key_type", "secret_key"})
    {
        auto bad = baseKeyFile(kp.second);
        bad[field] = json::Value(json::ValueType::Array);
        EXPECT_EQ(loadError(bad), invalidField(field)) << field;
    }
    {
        auto bad = baseKeyFile(kp.second);
        bad["manifest"] = "not valid";
        EXPECT_EQ(loadError(bad), invalidField("manifest"));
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
            loadError(bad),
            inKeyFile("The domain field must use the '[host.][subdomain.]domain.tld' format"));
    }
    // A token that an earlier build left pending is dropped and its
    // sequence is not used again; the last sequence cannot be passed
    for (auto const* field : {"pending_token_secret", "pending_signing_key"})
    {
        auto old = baseKeyFile(kp.second);
        old["token_sequence"] = 4;
        old[field] = "any";
        EXPECT_EQ(loadError(old), "") << field;
        auto const loaded = loadKeyFile(keyFile);
        EXPECT_EQ(loaded.sequence(), 5u) << field;
        EXPECT_FALSE(loaded.toJson().isMember(field)) << field;

        old["token_sequence"] = kMaxSequence;
        EXPECT_EQ(loadError(old), invalidField("token_sequence")) << field;
    }
}

TEST_F(SigningKeysTest, falcon_key_file)
{
    // A falcon key file reads back the same
    SigningKeys const falcon(KeyType::Falcon);
    saveKeyFile(keyFile, falcon);
    auto const loaded = loadKeyFile(keyFile);
    EXPECT_EQ(loaded.publicKey(), falcon.publicKey());
    EXPECT_TRUE(verify(
        falcon.publicKey(),
        makeSlice(std::string("data")),
        makeSlice(required(strUnHex(loaded.sign("data"))))));

    // A secret of another key type's size is refused: a falcon secret under
    // ed25519 or secp256k1, and a 32-byte secret under falcon
    auto const falconSecret = keyFileJson()["secret_key"];
    for (auto const* type : {"ed25519", "secp256k1"})
    {
        auto bad = baseKeyFile(randomSecretKey());
        bad["key_type"] = type;
        bad["secret_key"] = falconSecret;
        EXPECT_EQ(loadError(bad), invalidField("secret_key")) << type;
    }
    auto bad = baseKeyFile(randomSecretKey());
    bad["key_type"] = "falcon";
    EXPECT_EQ(loadError(bad), invalidField("secret_key"));
}

TEST_F(SigningKeysTest, sphincs_key_file)
{
    // A sphincs key file reads back the same, and signs
    SigningKeys const sphincs(KeyType::Sphincs);
    saveKeyFile(keyFile, sphincs);
    auto const loaded = loadKeyFile(keyFile);
    EXPECT_EQ(loaded.publicKey(), sphincs.publicKey());
    EXPECT_TRUE(verify(
        sphincs.publicKey(),
        makeSlice(std::string("data")),
        makeSlice(required(strUnHex(loaded.sign("data"))))));

    // A secret of another key type's size is refused: the 64-byte sphincs
    // secret under ed25519, secp256k1 or falcon, and a 32-byte secret under
    // sphincs
    auto const sphincsSecret = keyFileJson()["secret_key"];
    for (auto const* type : {"ed25519", "secp256k1", "falcon"})
    {
        auto bad = baseKeyFile(randomSecretKey());
        bad["key_type"] = type;
        bad["secret_key"] = sphincsSecret;
        EXPECT_EQ(loadError(bad), invalidField("secret_key")) << type;
    }
    auto bad = baseKeyFile(randomSecretKey());
    bad["key_type"] = "sphincs";
    EXPECT_EQ(loadError(bad), invalidField("secret_key"));
}

TEST_F(SigningKeysTest, external_key_file_fields)
{
    auto const kp = generateKeyPair(KeyType::Ed25519, randomSeed());
    json::Value jv;
    jv["key_type"] = "ed25519";
    jv["secret_key"] = "external";
    jv["token_sequence"] = 0;
    jv["revoked"] = false;
    EXPECT_EQ(loadError(jv), "Key file '" + keyFile.string() + "': missing \"public_key\" field");
    jv["public_key"] = "dummy public";
    EXPECT_EQ(loadError(jv), invalidField("public_key"));
    jv["public_key"] = json::Value(json::ValueType::Array);
    EXPECT_EQ(loadError(jv), invalidField("public_key"));
    jv["public_key"] = toBase58(TokenType::NodePublic, kp.first);
    jv["key_type"] = "secp256k1";
    EXPECT_EQ(
        loadError(jv),
        "Key file '" + keyFile.string() + "': \"key_type\" does not match \"public_key\"");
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
        auto const sig = required(strUnHex(keys.sign(data)));
        EXPECT_TRUE(verify(keys.publicKey(), makeSlice(data), makeSlice(sig)));

        SigningKeys const external(derivePublicKey(keyType, sk));
        EXPECT_EQ(
            errorOf([&] { (void)external.sign(data); }), "This key file cannot be used to sign.");
    }
}

TEST_F(SigningKeysTest, external_master)
{
    for (auto const keyType : kKeyTypes)
    {
        // The holder stands in for the hardware holding the master key
        SigningKeys const holder(keyType);
        SigningKeys keys(holder.publicKey());
        Signer const wrong = [&](Slice) { return required(strUnHex(holder.sign("foo"))); };
        std::uint32_t sequence = 0;

        for (auto const tokenKeyType : kKeyTypes)
        {
            auto const token = keys.createToken(tokenKeyType, signerOf(holder));
            auto const m = manifestOf(token.manifest, keys);
            EXPECT_EQ(m.sequence, ++sequence);
            EXPECT_EQ(keys.sequence(), sequence);
            EXPECT_EQ(
                required(m.signingKey), derivePublicKey(tokenKeyType, token.validationSecret));

            // A signature over other bytes makes no token
            auto const before = keys.toJson();
            EXPECT_EQ(errorOf([&] { keys.createToken(tokenKeyType, wrong); }), kBadManifest);
            EXPECT_EQ(keys.toJson(), before);
        }

        // Without a signer nothing can sign for a key outside the key file
        std::string const noSecret = "This key file cannot be used to sign.";
        EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Ed25519); }), noSecret);
        EXPECT_EQ(errorOf([&] { keys.revoke(); }), noSecret);

        EXPECT_EQ(errorOf([&] { keys.revoke(wrong); }), kBadManifest);
        EXPECT_FALSE(keys.isRevoked());
        EXPECT_TRUE(manifestOf(keys.revoke(signerOf(holder)), keys).revoked());
        EXPECT_TRUE(keys.isRevoked());
        EXPECT_EQ(
            errorOf([&] { keys.createToken(KeyType::Secp256k1, signerOf(holder)); }), kRevoked);
    }

    SigningKeys const holder(KeyType::Ed25519);
    SigningKeys exhausted(holder.publicKey(), kMaxSequence - 1);
    EXPECT_EQ(
        errorOf([&] { exhausted.createToken(KeyType::Secp256k1, signerOf(holder)); }), kExhausted);

    // A key file that holds the master secret does not call the signer
    SigningKeys own(KeyType::Ed25519);
    bool called = false;
    own.createToken(KeyType::Ed25519, [&](Slice) {
        called = true;
        return Blob{};
    });
    own.revoke([&](Slice) {
        called = true;
        return Blob{};
    });
    EXPECT_FALSE(called);
}

TEST_F(SigningKeysTest, external_signing_key)
{
    // The master key is in the key file here; the signing key is held elsewhere.
    SigningKeys const holder(KeyType::Ed25519);
    SigningKeys keys(KeyType::Ed25519);

    EXPECT_EQ(
        errorOf([&] { keys.createManifest(keys.publicKey(), signerOf(keys)); }),
        "The signing key must differ from the master key");
    EXPECT_EQ(
        errorOf([&] { keys.createManifest(holder.publicKey(), Signer{}); }),
        "The signing key's signature is needed");
    // The master key's signature in place of the signing key's
    EXPECT_EQ(
        errorOf([&] { keys.createManifest(holder.publicKey(), signerOf(keys)); }), kBadManifest);
    EXPECT_EQ(keys.sequence(), 0u);

    auto const m = manifestOf(keys.createManifest(holder.publicKey(), signerOf(holder)), keys);
    EXPECT_EQ(m.sequence, 1u);
    EXPECT_EQ(required(m.signingKey), holder.publicKey());
    EXPECT_EQ(keys.sequence(), 1u);

    // The signing key the current manifest names is refused for the next
    // token: ManifestCache::applyManifest returns BadEphemeralKey for it
    EXPECT_EQ(
        errorOf([&] { keys.createManifest(holder.publicKey(), signerOf(holder)); }),
        "The signing key is the current manifest's; a server rejects a manifest that reuses it");
    EXPECT_EQ(keys.sequence(), 1u);
    SigningKeys const next(KeyType::Ed25519);
    EXPECT_EQ(errorOf([&] { keys.createManifest(next.publicKey(), signerOf(next)); }), "");

    // Both keys held elsewhere: the master's signature is asked for first
    SigningKeys const master(KeyType::Ed25519);
    SigningKeys external(master.publicKey());
    std::vector<std::string> order;
    auto const named = [&](std::string const& name, SigningKeys const& key) {
        return [&, name](Slice bytes) {
            order.push_back(name);
            return signerOf(key)(bytes);
        };
    };
    manifestOf(
        external.createManifest(
            holder.publicKey(), named("signing", holder), named("master", master)),
        external);
    EXPECT_EQ(order, (std::vector<std::string>{"master", "signing"}));
    // The two signatures in each other's place
    EXPECT_EQ(
        errorOf(
            [&] { external.createManifest(next.publicKey(), signerOf(master), signerOf(next)); }),
        kBadManifest);
    EXPECT_EQ(external.sequence(), 1u);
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
    EXPECT_EQ(loadError(jv), inKeyFile(kBadManifest));

    // A token manifest on revoked keys
    jv = good;
    jv["revoked"] = true;
    EXPECT_EQ(loadError(jv), inKeyFile(kBadManifest));

    // A revocation manifest on keys that are not revoked
    SigningKeys revoked(KeyType::Ed25519);
    revoked.revoke();
    jv = good;
    jv["manifest"] = strHex(makeSlice(revoked.manifest()));
    EXPECT_EQ(loadError(jv), inKeyFile(kBadManifest));

    // A manifest of another key
    jv = good;
    jv["secret_key"] =
        toBase58(TokenType::NodePrivate, generateKeyPair(KeyType::Ed25519, randomSeed()).second);
    EXPECT_EQ(loadError(jv), inKeyFile(kBadManifest));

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
    SigningKeys const holder(KeyType::Secp256k1);
    SigningKeys keys(holder.publicKey());
    Signer const highS = [&](Slice bytes) {
        auto const high = withHighS(signerOf(holder)(bytes));
        EXPECT_EQ(ecdsaCanonicality(makeSlice(high)), ECDSACanonicality::Canonical);
        return high;
    };

    EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Secp256k1, highS); }), kBadManifest);
    EXPECT_EQ(keys.sequence(), 0u);

    // The fully canonical signature makes the token
    EXPECT_EQ(errorOf([&] { keys.createToken(KeyType::Secp256k1, signerOf(holder)); }), "");
    EXPECT_EQ(keys.sequence(), 1u);
}

}  // namespace xrpl::tools::test
