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
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <Fixtures.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr auto kKeyTypes = std::to_array<KeyType>({KeyType::Ed25519, KeyType::Secp256k1});
constexpr std::uint32_t kMaxSequence = std::numeric_limits<std::uint32_t>::max();

// The order n of the secp256k1 group, big-endian.
constexpr std::array<std::uint8_t, 32> kSecp256k1Order{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
    0xBA, 0xAE, 0xDC, 0xE6, 0xAF, 0x48, 0xA0, 0x3B, 0xBF, 0xD2, 0x5E, 0x8C, 0xD0, 0x36, 0x41, 0x41,
};

// The tags of a DER sequence and of a DER integer.
constexpr std::uint8_t kDerSequenceTag = 0x30;
constexpr std::uint8_t kDerIntegerTag = 0x02;
// A DER element starts with its tag and its length, one byte each.
constexpr std::size_t kDerHeaderBytes = 2;
// The bit of a DER integer's first byte that gives its sign.
constexpr std::uint8_t kSignBit = 0x80;
// The number of values of one byte.
constexpr int kByteValues = 256;
// The size of an Ed25519 signature.
constexpr std::size_t kEd25519SignatureBytes = 64;

struct SigningKeysTest : ::testing::Test
{
    TempDir dir;
    std::filesystem::path keyFile{dir.file("validator_keys.json")};

    // The error of loading the key file as it is.
    [[nodiscard]] std::string
    loadError() const
    {
        return errorOf([&] { return loadKeyFile(keyFile); });
    }

    // The error of loading a key file that holds @p fields.
    [[nodiscard]] std::string
    loadError(json::Value const& fields) const
    {
        writeFile(keyFile, fields.toStyledString());
        return loadError();
    }

    [[nodiscard]] json::Value
    keyFileJson() const
    {
        json::Reader reader;
        json::Value fields;
        EXPECT_TRUE(reader.parse(required(readFile(keyFile)), fields)) << keyFile;
        return fields;
    }

    // The error loadKeyFile gives for a problem fromJson reports.
    [[nodiscard]] std::string
    inKeyFile(std::string_view problem) const
    {
        return std::format("Key file '{}': {}", keyFile.string(), problem);
    }

    [[nodiscard]] static json::Value
    baseKeyFile(SecretKey const& secret)
    {
        json::Value fields;
        fields["key_type"] = "ed25519";
        fields["secret_key"] = toBase58(TokenType::NodePrivate, secret);
        fields["token_sequence"] = 1;
        fields["revoked"] = false;
        return fields;
    }
};

// The manifest of a token or a revocation, parsed and checked against the
// master key that made it.
[[nodiscard]] Manifest
manifestOf(std::string_view base64, SigningKeys const& keys)
{
    auto manifest = required(deserializeManifest(base64Decode(base64)));
    EXPECT_TRUE(manifest.verify());
    EXPECT_EQ(manifest.masterKey, keys.publicKey());
    return manifest;
}

// A signer that signs with the master key of @p holder: the test's stand-in
// for a key held outside the tool. @p holder must outlive the signer.
[[nodiscard]] Signer
signerOf(SigningKeys const& holder)
{
    return [&holder](Slice bytes) {
        return required(strUnHex(required(holder.sign(std::string(bytes.begin(), bytes.end())))));
    };
}

// The DER secp256k1 signature @p signature with S replaced by n - S: a
// signature that verifies over the same bytes but is not fully canonical.
[[nodiscard]] Blob
withHighS(Blob const& signature)
{
    // 30 <len> 02 <rlen> <R> 02 <slen> <S>, with S at most 33 bytes.
    std::size_t const rOffset = 2 * kDerHeaderBytes;
    std::size_t const rLength = signature.at(rOffset - 1);
    std::size_t const sOffset = rOffset + rLength;
    std::size_t const sLength = signature.at(sOffset + 1);
    std::size_t const used = std::min(sLength, kSecp256k1Order.size());
    std::array<std::uint8_t, kSecp256k1Order.size()> low{};
    auto const sEnd = signature.begin() + sOffset + kDerHeaderBytes + sLength;
    std::ranges::copy(sEnd - used, sEnd, low.end() - used);

    Blob high(kSecp256k1Order.size());
    int borrow = 0;
    for (std::size_t index = high.size(); index-- > 0;)
    {
        int const difference = kSecp256k1Order.at(index) - low.at(index) - borrow;
        borrow = difference < 0 ? 1 : 0;
        high[index] = static_cast<std::uint8_t>(difference + (borrow * kByteValues));
    }
    // n - S is above n / 2, so its first byte is never zero; DER needs a zero
    // byte before a first byte with the sign bit set.
    if ((high.front() & kSignBit) != 0)
        high.insert(high.begin(), 0);

    Blob out{kDerSequenceTag, 0, kDerIntegerTag, static_cast<std::uint8_t>(rLength)};
    out.append_range(std::span(signature).subspan(rOffset, rLength));
    out.push_back(kDerIntegerTag);
    out.push_back(static_cast<std::uint8_t>(high.size()));
    out.append_range(high);
    out[1] = static_cast<std::uint8_t>(out.size() - kDerHeaderBytes);
    return out;
}

}  // namespace

TEST_F(SigningKeysTest, key_file_round_trip)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys const keys(keyType);
        required(saveKeyFile(keyFile, keys));
        EXPECT_TRUE(std::filesystem::exists(keyFile));
        EXPECT_EQ(keys.toJson(), required(loadKeyFile(keyFile)).toJson());
    }

    // A token and a domain survive the round trip.
    SigningKeys keys(KeyType::Ed25519);
    required(keys.setDomain("validator.example.com"));
    // The keys store the token's manifest; the token itself is not needed.
    std::ignore = required(keys.createToken(KeyType::Secp256k1));
    required(saveKeyFile(keyFile, keys));
    EXPECT_EQ(keys.toJson(), required(loadKeyFile(keyFile)).toJson());
}

TEST_F(SigningKeysTest, empty_domain_is_no_domain)
{
    auto withEmptyDomain = baseKeyFile(generateKeyPair(KeyType::Ed25519, randomSeed()).second);
    withEmptyDomain["domain"] = "";
    ASSERT_EQ(loadError(withEmptyDomain), "");

    auto const keys = required(loadKeyFile(keyFile));
    EXPECT_FALSE(keys.domain());
    required(saveKeyFile(keyFile, keys));
    EXPECT_FALSE(keyFileJson().isMember("domain"));
}

TEST_F(SigningKeysTest, absent_manifest_is_no_manifest)
{
    ASSERT_EQ(loadError(baseKeyFile(generateKeyPair(KeyType::Ed25519, randomSeed()).second)), "");

    auto const keys = required(loadKeyFile(keyFile));
    EXPECT_FALSE(keys.manifest());
    EXPECT_FALSE(keys.storedManifest());
    required(saveKeyFile(keyFile, keys));
    EXPECT_FALSE(keyFileJson().isMember("manifest"));
}

TEST_F(SigningKeysTest, key_file_fields)
{
    EXPECT_EQ(loadError(), fileError("Failed to open file", keyFile, ENOENT));

    // Text that is not JSON, and JSON that is not an object.
    for (auto const* text : {"{{}", "[]"})
    {
        writeFile(keyFile, text);
        EXPECT_EQ(loadError(), std::format("Unable to parse json key file: {}", keyFile.string()))
            << text;
    }

    json::Value fields;
    fields["dummy"] = "field";
    for (auto const* field : {"key_type", "secret_key", "token_sequence", "revoked"})
    {
        EXPECT_EQ(loadError(fields), inKeyFile(std::format("missing \"{}\" field", field)));
        fields[field] = "dummy";
    }
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "key_type" field)"));

    auto const keyPair = generateKeyPair(KeyType::Ed25519, randomSeed());
    fields["key_type"] = "ed25519";
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "token_sequence" field)"));
    fields["token_sequence"] = -1;
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "token_sequence" field)"));
    fields["token_sequence"] = true;
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "token_sequence" field)"));
    fields["token_sequence"] = json::UInt(kMaxSequence);
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "revoked" field)"));
    fields["revoked"] = false;
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "secret_key" field)"));
    fields["secret_key"] = toBase58(TokenType::NodePrivate, keyPair.second);
    EXPECT_EQ(loadError(fields), "");

    // Optional fields with the wrong type or value.
    for (auto const* field : {"domain", "manifest"})
    {
        auto bad = baseKeyFile(keyPair.second);
        bad[field] = 1;
        EXPECT_EQ(loadError(bad), inKeyFile(std::format("invalid \"{}\" field", field)));
    }
    // A JSON array has no text form, so it is an invalid text field.
    for (auto const* field : {"key_type", "secret_key"})
    {
        auto bad = baseKeyFile(keyPair.second);
        bad[field] = json::Value(json::ValueType::Array);
        EXPECT_EQ(loadError(bad), inKeyFile(std::format("invalid \"{}\" field", field)));
    }
    {
        auto bad = baseKeyFile(keyPair.second);
        bad["manifest"] = "not valid";
        EXPECT_EQ(loadError(bad), inKeyFile(R"(invalid "manifest" field)"));
    }
    {
        auto bad = baseKeyFile(keyPair.second);
        bad["manifest"] = "";
        EXPECT_EQ(loadError(bad), inKeyFile(R"(invalid "manifest" field)"));
    }
    {
        auto bad = baseKeyFile(keyPair.second);
        bad["domain"] = "-bad.example";
        EXPECT_EQ(loadError(bad), inKeyFile(kDomainFormat));
    }
    // A token that an earlier build left pending is dropped and its
    // sequence is not used again; the last sequence cannot be passed.
    for (auto const* field : {"pending_token_secret", "pending_signing_key"})
    {
        auto old = baseKeyFile(keyPair.second);
        old["token_sequence"] = 4;
        old[field] = "any";
        EXPECT_EQ(loadError(old), "") << field;
        auto const loaded = required(loadKeyFile(keyFile));
        EXPECT_EQ(loaded.sequence(), 5u) << field;
        EXPECT_FALSE(loaded.toJson().isMember(field)) << field;

        old["token_sequence"] = kMaxSequence;
        EXPECT_EQ(loadError(old), inKeyFile(R"(invalid "token_sequence" field)")) << field;
    }
}

TEST_F(SigningKeysTest, external_key_file_fields)
{
    auto const keyPair = generateKeyPair(KeyType::Ed25519, randomSeed());
    json::Value fields;
    fields["key_type"] = "ed25519";
    fields["secret_key"] = "external";
    fields["token_sequence"] = 0;
    fields["revoked"] = false;
    EXPECT_EQ(loadError(fields), inKeyFile(R"(missing "public_key" field)"));
    fields["public_key"] = "dummy public";
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "public_key" field)"));
    fields["public_key"] = json::Value(json::ValueType::Array);
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "public_key" field)"));
    // A small-order Ed25519 key is not a master key.
    fields["public_key"] =
        toBase58(TokenType::NodePublic, PublicKey(makeSlice(kEd25519SmallOrderPoints[0])));
    EXPECT_EQ(loadError(fields), inKeyFile(R"(invalid "public_key" field)"));
    fields["public_key"] = toBase58(TokenType::NodePublic, keyPair.first);
    fields["key_type"] = "secp256k1";
    EXPECT_EQ(loadError(fields), inKeyFile(R"("key_type" does not match "public_key")"));
    fields["key_type"] = "ed25519";
    EXPECT_EQ(loadError(fields), "");

    auto const keys = required(loadKeyFile(keyFile));
    EXPECT_EQ(keys.toJson()["secret_key"].asString(), "external");
    EXPECT_EQ(keys.publicKey(), keyPair.first);
    EXPECT_EQ(keys.toJson(), SigningKeys(keyPair.first).toJson());
}

TEST_F(SigningKeysTest, create_token)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys keys(keyType);
        std::uint32_t sequence = 0;
        for (auto const tokenKeyType : kKeyTypes)
        {
            auto const token = required(keys.createToken(tokenKeyType));
            auto const manifest = manifestOf(token.manifest, keys);
            EXPECT_EQ(manifest.sequence, ++sequence);
            EXPECT_EQ(keys.sequence(), sequence);
            ASSERT_TRUE(manifest.signingKey);
            EXPECT_EQ(
                required(manifest.signingKey),
                derivePublicKey(tokenKeyType, token.validationSecret));
            auto const stored = required(keys.manifest());
            EXPECT_EQ(base64Encode(stored.data(), stored.size()), token.manifest);
        }
    }

    auto const keyPair = generateKeyPair(KeyType::Ed25519, randomSeed());
    {
        SigningKeys keys(KeyType::Ed25519, keyPair.second, kMaxSequence - 1);
        EXPECT_EQ(errorOf([&] { return keys.createToken(KeyType::Secp256k1); }), kExhausted);
    }
    {
        // A key migrated from a publisher whose manifests carried the list
        // sequence continues from that sequence.
        SigningKeys keys(KeyType::Ed25519, keyPair.second, 2'026'091'301);
        auto const manifest =
            manifestOf(required(keys.createToken(KeyType::Ed25519)).manifest, keys);
        EXPECT_EQ(manifest.sequence, 2'026'091'302u);
    }
    {
        SigningKeys keys(KeyType::Ed25519);
        // Only the revoked state is needed, not the revocation.
        std::ignore = required(keys.revoke());
        EXPECT_EQ(errorOf([&] { return keys.createToken(KeyType::Secp256k1); }), kRevoked);
    }
}

TEST_F(SigningKeysTest, token_with_domain)
{
    SigningKeys keys(KeyType::Ed25519);
    required(keys.setDomain("validator.example.com"));
    auto const manifest = manifestOf(required(keys.createToken(KeyType::Secp256k1)).manifest, keys);
    EXPECT_EQ(manifest.domain, "validator.example.com");
    EXPECT_EQ(
        keys.attestationData(),
        std::format(
            "[domain-attestation-blob:validator.example.com:{}]",
            toBase58(TokenType::NodePublic, keys.publicKey())));

    for (auto const* bad : {"a.b", "-bad.example", "nodots"})
        EXPECT_EQ(errorOf([&] { return keys.setDomain(bad); }), kDomainFormat) << bad;
    EXPECT_EQ(errorOf([&] { return keys.setDomain(std::string{}); }), kDomainFormat);
    required(keys.setDomain(std::nullopt));
    EXPECT_FALSE(keys.domain());
}

TEST_F(SigningKeysTest, revoke)
{
    for (auto const keyType : kKeyTypes)
    {
        SigningKeys keys(keyType);
        auto const manifest = manifestOf(required(keys.revoke()), keys);
        EXPECT_TRUE(manifest.revoked());
        EXPECT_FALSE(manifest.signingKey);
        EXPECT_TRUE(keys.isRevoked());
        // Revoking again is allowed.
        EXPECT_TRUE(manifestOf(required(keys.revoke()), keys).revoked());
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
        auto const secret = generateSecretKey(keyType, generateSeed("test"));
        SigningKeys const keys(keyType, secret, 1);
        EXPECT_EQ(keys.sign(data), expected.at(keyType));
        auto const signature = required(strUnHex(required(keys.sign(data))));
        EXPECT_TRUE(verify(keys.publicKey(), makeSlice(data), makeSlice(signature)));

        SigningKeys const external(derivePublicKey(keyType, secret));
        EXPECT_EQ(errorOf([&] { return external.sign(data); }), kNoSecret);
    }
}

TEST_F(SigningKeysTest, external_master)
{
    for (auto const keyType : kKeyTypes)
    {
        // The holder stands in for the hardware holding the master key.
        SigningKeys const holder(keyType);
        SigningKeys keys(holder.publicKey());
        Signer const wrong = [&](Slice) {
            return required(strUnHex(required(holder.sign("foo"))));
        };
        std::uint32_t sequence = 0;

        for (auto const tokenKeyType : kKeyTypes)
        {
            auto const token = required(keys.createToken(tokenKeyType, signerOf(holder)));
            auto const manifest = manifestOf(token.manifest, keys);
            EXPECT_EQ(manifest.sequence, ++sequence);
            EXPECT_EQ(keys.sequence(), sequence);
            EXPECT_EQ(
                required(manifest.signingKey),
                derivePublicKey(tokenKeyType, token.validationSecret));

            // A signature over other bytes makes no token.
            auto const before = keys.toJson();
            EXPECT_EQ(errorOf([&] { return keys.createToken(tokenKeyType, wrong); }), kBadManifest);
            EXPECT_EQ(keys.toJson(), before);
        }

        // Without a signer nothing can sign for a key outside the key file.
        EXPECT_EQ(errorOf([&] { return keys.createToken(KeyType::Ed25519); }), kNoSecret);
        EXPECT_EQ(errorOf([&] { return keys.revoke(); }), kNoSecret);

        EXPECT_EQ(errorOf([&] { return keys.revoke(wrong); }), kBadManifest);
        EXPECT_FALSE(keys.isRevoked());
        EXPECT_TRUE(manifestOf(required(keys.revoke(signerOf(holder))), keys).revoked());
        EXPECT_TRUE(keys.isRevoked());
        EXPECT_EQ(
            errorOf([&] { return keys.createToken(KeyType::Secp256k1, signerOf(holder)); }),
            kRevoked);
    }

    SigningKeys const holder(KeyType::Ed25519);
    SigningKeys exhausted(holder.publicKey(), kMaxSequence - 1);
    EXPECT_EQ(
        errorOf([&] { return exhausted.createToken(KeyType::Secp256k1, signerOf(holder)); }),
        kExhausted);

    // A key file that holds the master secret does not call the signer.
    SigningKeys own(KeyType::Ed25519);
    bool called = false;
    Signer const mustNotSign = [&](Slice) {
        called = true;
        return Blob{};
    };
    // Only whether the signer is called is checked.
    std::ignore = required(own.createToken(KeyType::Ed25519, mustNotSign));
    std::ignore = required(own.revoke(mustNotSign));
    EXPECT_FALSE(called);
}

TEST_F(SigningKeysTest, external_signing_key)
{
    // The master key is in the key file here; the signing key is held elsewhere.
    SigningKeys const holder(KeyType::Ed25519);
    SigningKeys keys(KeyType::Ed25519);

    EXPECT_EQ(
        errorOf([&] { return keys.createManifest(keys.publicKey(), signerOf(keys)); }),
        "The signing key must differ from the master key");
    EXPECT_EQ(
        errorOf([&] { return keys.createManifest(holder.publicKey(), Signer{}); }),
        "The signing key's signature is needed");
    // The master key's signature in place of the signing key's.
    EXPECT_EQ(
        errorOf([&] { return keys.createManifest(holder.publicKey(), signerOf(keys)); }),
        kBadManifest);
    EXPECT_EQ(keys.sequence(), 0u);

    auto const manifest =
        manifestOf(required(keys.createManifest(holder.publicKey(), signerOf(holder))), keys);
    EXPECT_EQ(manifest.sequence, 1u);
    EXPECT_EQ(required(manifest.signingKey), holder.publicKey());
    EXPECT_EQ(keys.sequence(), 1u);

    // The signing key the current manifest names is refused for the next
    // token: ManifestCache::applyManifest returns BadEphemeralKey for it.
    EXPECT_EQ(
        errorOf([&] { return keys.createManifest(holder.publicKey(), signerOf(holder)); }),
        "The signing key is the current manifest's; a server rejects a manifest that reuses it");
    EXPECT_EQ(keys.sequence(), 1u);
    SigningKeys const next(KeyType::Ed25519);
    EXPECT_EQ(errorOf([&] { return keys.createManifest(next.publicKey(), signerOf(next)); }), "");

    // Both keys held elsewhere: the master's signature is asked for first.
    SigningKeys const master(KeyType::Ed25519);
    SigningKeys external(master.publicKey());
    std::vector<std::string> order;
    auto const named = [&](std::string const& name, SigningKeys const& key) {
        return [&, name](Slice bytes) {
            order.push_back(name);
            return signerOf(key)(bytes);
        };
    };
    auto const delegated = manifestOf(
        required(external.createManifest(
            holder.publicKey(), named("signing", holder), named("master", master))),
        external);
    EXPECT_EQ(required(delegated.signingKey), holder.publicKey());
    EXPECT_EQ(order, (std::vector<std::string>{"master", "signing"}));
    // The two signatures in each other's place.
    EXPECT_EQ(
        errorOf([&] {
            return external.createManifest(next.publicKey(), signerOf(master), signerOf(next));
        }),
        kBadManifest);
    EXPECT_EQ(external.sequence(), 1u);
}

TEST_F(SigningKeysTest, stored_manifest_is_checked)
{
    SigningKeys keys(KeyType::Ed25519);
    // The keys store the token's manifest; the token itself is not needed.
    std::ignore = required(keys.createToken(KeyType::Ed25519));
    required(saveKeyFile(keyFile, keys));
    auto const good = keyFileJson();
    EXPECT_EQ(loadError(good), "");

    // Hex that is not a manifest.
    auto fields = good;
    fields["manifest"] = "00";
    EXPECT_EQ(loadError(fields), inKeyFile(kBadManifest));

    // A token manifest on revoked keys.
    fields = good;
    fields["revoked"] = true;
    EXPECT_EQ(loadError(fields), inKeyFile(kBadManifest));

    // A revocation manifest on keys that are not revoked.
    SigningKeys revoked(KeyType::Ed25519);
    // The key file takes the revocation as the keys store it, in hex.
    std::ignore = required(revoked.revoke());
    fields = good;
    fields["manifest"] = strHex(makeSlice(required(revoked.manifest())));
    EXPECT_EQ(loadError(fields), inKeyFile(kBadManifest));

    // A manifest of another key.
    fields = good;
    fields["secret_key"] =
        toBase58(TokenType::NodePrivate, generateKeyPair(KeyType::Ed25519, randomSeed()).second);
    EXPECT_EQ(loadError(fields), inKeyFile(kBadManifest));

    // A manifest above token_sequence loads, so the keys can still be revoked,
    // but makes no token: the next one would not be newer than it.
    fields = good;
    fields["token_sequence"] = 0;
    EXPECT_EQ(loadError(fields), "");
    {
        auto loaded = required(loadKeyFile(keyFile));
        std::string const stale =
            "The stored manifest has sequence 1, above token_sequence 0; a server would reject "
            "the next token as stale";
        EXPECT_EQ(errorOf([&] { return loaded.createToken(KeyType::Secp256k1); }), stale);
        EXPECT_EQ(loaded.sequence(), 0u);
        EXPECT_TRUE(manifestOf(required(loaded.revoke()), loaded).revoked());
    }

    // A token_sequence above the manifest, as a migrated key file sets it,
    // continues from there.
    fields = good;
    fields["token_sequence"] = 5;
    EXPECT_EQ(loadError(fields), "");
    {
        auto loaded = required(loadKeyFile(keyFile));
        EXPECT_EQ(
            manifestOf(required(loaded.createToken(KeyType::Secp256k1)).manifest, loaded).sequence,
            6u);
    }
}

TEST_F(SigningKeysTest, non_canonical_signature_refused)
{
    SigningKeys const holder(KeyType::Secp256k1);
    SigningKeys keys(holder.publicKey());
    Signer const highS = [&](Slice bytes) {
        auto const high = withHighS(required(signerOf(holder)(bytes)));
        // The signature verifies, but is not fully canonical.
        auto const digest = sha512Half(bytes);
        EXPECT_TRUE(verifyDigest(holder.publicKey(), digest, makeSlice(high), false));
        EXPECT_FALSE(verifyDigest(holder.publicKey(), digest, makeSlice(high), true));
        return high;
    };

    EXPECT_EQ(errorOf([&] { return keys.createToken(KeyType::Secp256k1, highS); }), kBadManifest);
    EXPECT_EQ(keys.sequence(), 0u);

    // The fully canonical signature makes the token.
    EXPECT_EQ(errorOf([&] { return keys.createToken(KeyType::Secp256k1, signerOf(holder)); }), "");
    EXPECT_EQ(keys.sequence(), 1u);
}

TEST_F(SigningKeysTest, weak_ed25519_key_refused)
{
    // The encoded identity point is a small-order key: the signature
    // R = identity, S = 0 verifies under it for every message.
    PublicKey const weakKey(makeSlice(kEd25519SmallOrderPoints[0]));
    ASSERT_TRUE(isWeakEd25519Key(weakKey.slice()));
    EXPECT_FALSE(acceptedKey(weakKey.slice()));
    Blob forged(kEd25519SignatureBytes, 0);
    forged[0] = 1;
    auto const [goodKey, goodSecret] = generateKeyPair(KeyType::Ed25519, randomSeed());

    auto const serialize = [](STObject const& manifest) {
        Serializer serializer;
        manifest.add(serializer);
        return std::string(static_cast<char const*>(serializer.data()), serializer.size());
    };

    // Weak master key, with a master signature that nobody made.
    STObject weakMaster(sfGeneric);
    weakMaster[sfSequence] = 1u;
    weakMaster[sfPublicKey] = weakKey;
    weakMaster[sfSigningPubKey] = goodKey;
    xrpl::sign(weakMaster, HashPrefix::Manifest, KeyType::Ed25519, goodSecret);
    weakMaster[sfMasterSignature] = makeSlice(forged);

    // Weak signing key, with a signature that nobody made.
    STObject weakSigning(sfGeneric);
    weakSigning[sfSequence] = 1u;
    weakSigning[sfPublicKey] = goodKey;
    weakSigning[sfSigningPubKey] = weakKey;
    weakSigning[sfSignature] = makeSlice(forged);
    xrpl::sign(weakSigning, HashPrefix::Manifest, KeyType::Ed25519, goodSecret, sfMasterSignature);

    for (auto const& text : {serialize(weakMaster), serialize(weakSigning)})
    {
        // The signatures verify, so only the key check refuses the manifest.
        EXPECT_TRUE(required(deserializeManifest(text)).verify());
        EXPECT_FALSE(parseManifest(base64Encode(text)));
    }

    // A manifest under two good keys parses.
    auto const [otherKey, otherSecret] = generateKeyPair(KeyType::Ed25519, randomSeed());
    EXPECT_TRUE(
        parseManifest(base64Encode(makeManifest(goodKey, goodSecret, otherKey, otherSecret, 1))));
}

}  // namespace xrpl::tools::test
