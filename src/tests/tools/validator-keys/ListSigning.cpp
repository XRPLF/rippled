#include <tools/validator-keys/ListSigning.h>

#include <tools/validator-keys/SigningKeys.h>

#include <xrpl/basics/FileUtilities.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <gtest/gtest.h>

#include <Fixtures.h>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr std::string_view kNotObject = "Not a JSON object";

struct ListSigningTest : ::testing::Test
{
    Publisher const publisher;
    std::vector<ValidatorToken> const validators = makeValidators(3);
    std::uint32_t const now = 1000;
    UnsignedList const list = parseUnsignedList(unsignedListText(validators, 7, now + 100));
    std::string const signature =
        signList(list, publisher.signingKey, publisher.token.validationSecret);

    [[nodiscard]] json::Value
    signed1() const
    {
        return makeSignedList(
            publisher.token.manifest,
            publisher.manifest.masterKey,
            list,
            signature,
            1,
            std::nullopt,
            now);
    }

    [[nodiscard]] json::Value
    signed2() const
    {
        return makeSignedList(
            publisher.token.manifest,
            publisher.manifest.masterKey,
            list,
            signature,
            2,
            std::nullopt,
            now);
    }

    static std::string
    errorOfParse(std::string const& text)
    {
        return errorOf([&] { std::ignore = parseUnsignedList(text); });
    }

    // Verifies and expects @p error among the report's errors.
    void
    expectError(
        json::Value const& doc,
        std::string const& error,
        std::optional<UnsignedList> const& roster = std::nullopt,
        std::optional<PublicKey> const& key = std::nullopt,
        std::optional<std::uint32_t> at = std::nullopt) const
    {
        auto const report = verifyList(doc, roster, key, at.value_or(now));
        EXPECT_FALSE(report["ok"].asBool());
        bool found = false;
        for (auto const& e : report["errors"])
            found = found || e.asString() == error;
        EXPECT_TRUE(found) << to_string(report);
    }

    void
    expectOk(json::Value const& doc) const
    {
        auto const report = verifyList(doc, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
    }
};

}  // namespace

TEST_F(ListSigningTest, parse_unsigned_list)
{
    {
        auto const l = parseUnsignedList(unsignedListText(validators, 5, 1000, 500));
        EXPECT_EQ(l.sequence, 5u);
        EXPECT_EQ(l.expiration, 1000u);
        EXPECT_EQ(l.effective, 500u);
        EXPECT_EQ(l.validators.size(), 3u);
        EXPECT_EQ(
            l.validators[0],
            required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey);
    }
    {
        // The signed bytes are the list as json::to_string writes it, so the
        // layout and comments of the file do not reach the blob
        auto const text = unsignedListText(validators, 5, 1000);
        auto const l = parseUnsignedList(text);
        EXPECT_FALSE(l.effective);
        EXPECT_TRUE(l.bytes.starts_with(R"({"expiration":1000,"sequence":5,"validators":[{)"))
            << l.bytes;

        std::string crlf = "// list\r\n";
        for (char const c : text)
            crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
        EXPECT_EQ(parseUnsignedList(crlf).bytes, l.bytes);
    }

    EXPECT_EQ(errorOfParse("[1, 2]"), kNotObject);
    EXPECT_EQ(errorOfParse("{\"sequence\": "), kNotObject);

    std::string const sequenceError = "\"sequence\" must be an integer from 1 to 2147483647";
    std::string const expirationError = "\"expiration\" must be an integer from 1 to 2147483647";
    EXPECT_EQ(errorOfParse("{\"expiration\": 1, \"validators\": []}"), sequenceError);
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 0, \"expiration\": 1, \"validators\": []}"), sequenceError);
    EXPECT_EQ(
        errorOfParse("{\"sequence\": true, \"expiration\": 1, \"validators\": []}"), sequenceError);
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 2147483648, \"expiration\": 1, \"validators\": []}"),
        sequenceError);
    EXPECT_EQ(errorOfParse("{\"sequence\": 1, \"validators\": []}"), expirationError);
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 1, \"expiration\": -1, \"validators\": []}"), expirationError);
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 1, \"expiration\": 0, \"validators\": []}"), expirationError);
    EXPECT_EQ(
        errorOfParse(
            "{\"sequence\": 1, \"effective\": 1000, \"expiration\": 1000, \"validators\": []}"),
        "\"effective\" must be earlier than \"expiration\"");
    EXPECT_EQ(
        errorOfParse(
            "{\"sequence\": 1, \"effective\": \"x\", \"expiration\": 1000, \"validators\": []}"),
        "\"effective\" must be an integer from 0 to 2147483647");
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 1, \"expiration\": 1000, \"validators\": []}"),
        "\"validators\" must be a non-empty array");
    EXPECT_EQ(
        errorOfParse("{\"sequence\": 1, \"expiration\": 1000, \"validators\": [{}]}"),
        "every validator needs a \"validation_public_key\" string");
    for (auto const* bad :
         {"zz", "ED00", "FF00000000000000000000000000000000000000000000000000000000000000"})
    {
        EXPECT_EQ(
            errorOfParse(
                std::string(
                    "{\"sequence\": 1, \"expiration\": 1000, \"validators\": "
                    "[{\"validation_public_key\": \"") +
                bad + "\"}]}"),
            std::string("\"validation_public_key\" is not a hex public key: ") + bad);
    }
    {
        auto const key =
            strHex(required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey);
        auto const other =
            strHex(required(deserializeManifest(base64Decode(validators[1].manifest))).masterKey);
        auto const entry = [](std::string const& key, std::string const& manifest) {
            return "{\"sequence\": 1, \"expiration\": 1000, \"validators\": "
                   "[{\"validation_public_key\": \"" +
                key + R"(", "manifest": )" + manifest + "}]}";
        };
        EXPECT_EQ(
            errorOfParse(entry(other, "\"" + validators[0].manifest + "\"")),
            "\"manifest\" belongs to another key than " + other);
        EXPECT_EQ(errorOfParse(entry(key, "\"AAAA\"")), "\"manifest\" does not verify for " + key);
        EXPECT_EQ(errorOfParse(entry(key, "5")), "\"manifest\" must be a base64 string for " + key);
    }
}

TEST_F(ListSigningTest, unsigned_list_edges)
{
    std::string const head = R"({"sequence": 1, "expiration": 1000)";
    std::string const validatorsError = "\"validators\" must be a non-empty array";
    EXPECT_EQ(errorOfParse(head + "}"), validatorsError);
    EXPECT_EQ(errorOfParse(head + ", \"validators\": 5}"), validatorsError);

    std::string const keyError = "every validator needs a \"validation_public_key\" string";
    EXPECT_EQ(errorOfParse(head + ", \"validators\": [5]}"), keyError);
    EXPECT_EQ(errorOfParse(head + ", \"validators\": [{\"validation_public_key\": 5}]}"), keyError);

    auto const key = required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey;
    auto const l = parseUnsignedList(
        head + R"(, "validators": [{"validation_public_key": ")" + strHex(key) + "\"}]}");
    ASSERT_EQ(l.validators.size(), 1u);
    EXPECT_EQ(l.validators[0], key);

    // A key listed twice would count its publisher twice on a server
    auto const entry = R"({"validation_public_key": ")" + strHex(key) + "\"}";
    EXPECT_EQ(
        errorOfParse(head + ", \"validators\": [" + entry + ", " + entry + "]}"),
        "\"validators\" lists " + strHex(key) + " more than once");

    // A manifest of exactly the most base64 characters is read, one more is not
    auto const entryWith = [&](std::string const& manifest) {
        return head + R"(, "validators": [{"validation_public_key": ")" + strHex(key) +
            R"(", "manifest": ")" + manifest + "\"}]}";
    };
    auto const& real = validators[0].manifest;
    ASSERT_LT(real.size(), kMaxManifestBase64);
    EXPECT_EQ(
        errorOfParse(entryWith(real + std::string(kMaxManifestBase64 - real.size(), '='))), "");
    EXPECT_EQ(
        errorOfParse(entryWith(real + std::string(kMaxManifestBase64 + 1 - real.size(), '='))),
        "\"manifest\" does not verify for " + strHex(key));
}

TEST_F(ListSigningTest, files)
{
    TempDir const dir;

    // A token file as create_token writes it: header, comment, 72-character lines
    auto const tokenFile = std::filesystem::path(dir.file("token.txt"));
    {
        std::string text = "# validator public key: " +
            toBase58(TokenType::NodePublic, publisher.keys.publicKey()) + "\n\n[validator_token]\n";
        auto const body = tokenToBase64(publisher.token);
        for (std::size_t i = 0; i < body.size(); i += 72)
            text += body.substr(i, 72) + "\n";
        writeFile(tokenFile, text);
    }
    auto const token = loadTokenFile(tokenFile);
    EXPECT_EQ(token.manifest, publisher.token.manifest);
    EXPECT_EQ(strHex(token.validationSecret), strHex(publisher.token.validationSecret));

    auto const manifestFile = std::filesystem::path(dir.file("manifest.txt"));
    writeFile(manifestFile, "# publisher manifest\n" + publisher.token.manifest + "\n");
    auto const manifest = loadManifestFile(manifestFile);
    EXPECT_EQ(manifest.masterKey, publisher.manifest.masterKey);
    EXPECT_EQ(manifest.signingKey, publisher.manifest.signingKey);

    EXPECT_EQ(
        errorOf([&] { std::ignore = loadTokenFile(manifestFile); }),
        "Not a validator token: " + manifestFile.string());
    auto const bad = std::filesystem::path(dir.file("bad-manifest.txt"));
    writeFile(bad, "AAAA\n");
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadManifestFile(bad); }),
        "Not a valid manifest: " + bad.string());
    auto const missing = std::filesystem::path(dir.file("missing.txt"));
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadManifestFile(missing); }),
        "Failed to open file: " + missing.string());

    auto const listFile = std::filesystem::path(dir.file("unsigned.json"));
    writeFile(listFile, unsignedListText(validators, 3, 5000));
    EXPECT_EQ(loadUnsignedList(listFile).sequence, 3u);
}

TEST_F(ListSigningTest, oversized_files)
{
    TempDir const dir;

    auto const listFile = std::filesystem::path(dir.file("unsigned.json"));
    writeFile(listFile, std::string((4 * 1024 * 1024) + 1, ' '));
    EXPECT_EQ(
        errorOf([&] { std::ignore = loadUnsignedList(listFile); }),
        "File is larger than 4194304 bytes: " + listFile.string());
}

TEST_F(ListSigningTest, sign_and_verify_version_1)
{
    auto const v1 = signed1();
    EXPECT_EQ(v1[jss::version].asUInt(), 1u);
    EXPECT_EQ(v1[jss::public_key].asString(), strHex(publisher.manifest.masterKey));
    EXPECT_EQ(v1[jss::manifest].asString(), publisher.token.manifest);
    EXPECT_EQ(base64Decode(v1[jss::blob].asString()), list.bytes);
    EXPECT_EQ(v1[jss::signature].asString(), signature);

    auto const report = verifyList(v1, list, publisher.manifest.masterKey, now);
    EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
    EXPECT_EQ(report["blobs"].size(), 1u);
    EXPECT_EQ(report["blobs"][0u][jss::sequence].asUInt(), 7u);
    EXPECT_EQ(report["blobs"][0u][jss::validators].asUInt(), 3u);
    EXPECT_FALSE(report["blobs"][0u]["expired"].asBool());
    EXPECT_EQ(report["manifest_sequence"].asUInt(), 1u);
    EXPECT_EQ(report["signing_key"].asString(), strHex(publisher.signingKey));

    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                list,
                signature,
                3,
                std::nullopt,
                now);
        }),
        "Unsupported list version");
}

TEST_F(ListSigningTest, sign_refuses_expired_list)
{
    std::string const expired =
        R"(The list's "expiration" is not after now; a server would take it as expired)";
    auto const sign = [&](std::uint32_t now) {
        return makeSignedList(
            publisher.token.manifest,
            publisher.manifest.masterKey,
            list,
            signature,
            1,
            std::nullopt,
            now);
    };

    EXPECT_EQ(errorOf([&] { sign(list.expiration); }), expired);
    EXPECT_EQ(errorOf([&] { sign(list.expiration - 1); }), "");
    EXPECT_EQ(sign(list.expiration - 1)[jss::signature].asString(), signature);

    EXPECT_EQ(errorOf([&] { requireUnexpired(list, list.expiration); }), expired);
    EXPECT_EQ(errorOf([&] { requireUnexpired(list, list.expiration - 1); }), "");
}

TEST_F(ListSigningTest, sign_and_verify_version_2)
{
    auto const v2 = signed2();
    EXPECT_EQ(v2[jss::version].asUInt(), 2u);
    EXPECT_EQ(v2[jss::blobs_v2].size(), 1u);
    EXPECT_FALSE(v2.isMember(jss::blob));
    expectOk(v2);

    // A second blob appended under the same manifest
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300, now + 200));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);
    auto const v2b = makeSignedList(
        publisher.token.manifest, publisher.manifest.masterKey, later, laterSig, 2, v2, now);
    EXPECT_EQ(v2b[jss::blobs_v2].size(), 2u);
    EXPECT_EQ(v2b[jss::blobs_v2][0u][jss::signature].asString(), signature);
    {
        auto const report = verifyList(v2b, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["blobs"][1u][jss::effective].asUInt(), now + 200);
    }

    // A manifest string that decodes to the token's bytes is the token's
    {
        auto aliased = v2;
        aliased[jss::manifest] = publisher.token.manifest + "!";
        auto const v2a = makeSignedList(
            publisher.token.manifest,
            publisher.manifest.masterKey,
            later,
            laterSig,
            2,
            aliased,
            now);
        EXPECT_EQ(v2a[jss::blobs_v2].size(), 2u);
    }

    // After the signing key rotates a server verifies every blob under the
    // newest manifest, so the document under the older one is refused.
    SigningKeys rotated = publisher.keys;
    auto const token2 = rotated.createToken(KeyType::Ed25519);
    auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
    auto const signingKey2 = required(manifest2.signingKey);
    auto const sign2 = [&](std::string const& bytes) {
        return strHex(sign(signingKey2, token2.validationSecret, makeSlice(bytes)));
    };
    auto const third = parseUnsignedList(unsignedListText(validators, 9, now + 400, now + 350));
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                token2.manifest, manifest2.masterKey, third, sign2(third.bytes), 2, v2b, now);
        }),
        "The list to append to holds a blob under an older manifest; sign its lists again with "
        "this token, without --append");
    auto const v2c = makeSignedList(
        token2.manifest, manifest2.masterKey, third, sign2(third.bytes), 2, std::nullopt, now);
    {
        auto const report = verifyList(v2c, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["manifest_sequence"].asUInt(), 2u);
        EXPECT_EQ(report["signing_key"].asString(), strHex(signingKey2));
    }

    // Appending under the older token would downgrade the published manifest
    auto const fourth = parseUnsignedList(unsignedListText(validators, 10, now + 500));
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                fourth,
                signList(fourth, publisher.signingKey, publisher.token.validationSecret),
                2,
                v2c,
                now);
        }),
        "The list to append to was signed under manifest sequence 2; append with a token whose "
        "manifest sequence is higher");

    // Append refuses the wrong shape, another publisher, a broken blob and a full list
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                list,
                signature,
                1,
                v2,
                now);
        }),
        "A version 1 list holds one blob; use version 2 to append");
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                list,
                signature,
                2,
                signed1(),
                now);
        }),
        "The list to append to is not a version 2 list");
    {
        Publisher const other;
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    other.token.manifest, other.manifest.masterKey, list, signature, 2, v2, now);
            }),
            "The list to append to belongs to another master key");
    }
    {
        auto broken = v2;
        broken[jss::blobs_v2][0u][jss::blob] = 5;
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    token2.manifest, manifest2.masterKey, third, "00", 2, broken, now);
            }),
            "The list to append to holds an invalid blob");
    }
    {
        auto full = v2;
        while (full[jss::blobs_v2].size() < 5)
            full[jss::blobs_v2].append(full[jss::blobs_v2][0u]);
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    publisher.token.manifest,
                    publisher.manifest.masterKey,
                    list,
                    signature,
                    2,
                    full,
                    now);
            }),
            "The list to append to already holds 5 blobs");
    }
}

TEST_F(ListSigningTest, append_checks_entries)
{
    auto const v2 = signed2();
    std::string const invalidBlob = "The list to append to holds an invalid blob";
    std::string const invalidManifest = "The list to append to holds an invalid manifest";
    std::string const badSignature =
        "The list to append to holds a blob whose signature does not verify";
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);
    auto const append = [&](json::Value const& existing) {
        return makeSignedList(
            publisher.token.manifest,
            publisher.manifest.masterKey,
            later,
            laterSig,
            2,
            existing,
            now);
    };
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] { append(existing); });
    };

    // Malformed entries
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u].removeMember(jss::signature);
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::blob] = "not base64!";
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        // Not canonical: the decoder drops the extra padding
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::blob] = v2[jss::blobs_v2][0u][jss::blob].asString() + "=";
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::signature] = "zz";
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::manifest] = 5;
        EXPECT_EQ(appendError(doc), invalidManifest);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::manifest] = "AAAA";
        EXPECT_EQ(appendError(doc), invalidManifest);
    }
    {
        auto doc = v2;
        doc[jss::manifest] = "AAAA";
        EXPECT_EQ(appendError(doc), invalidManifest);
    }

    // A signature or a blob changed under the same manifest
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::signature] = laterSig;
        EXPECT_EQ(appendError(doc), badSignature);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::blob] = base64Encode(later.bytes);
        EXPECT_EQ(appendError(doc), badSignature);
    }

    // An entry carrying the token's manifest is verified and copied as it is
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::manifest] = publisher.token.manifest;
        auto const out = append(doc);
        EXPECT_EQ(out[jss::blobs_v2].size(), 2u);
        EXPECT_EQ(out[jss::blobs_v2][0u][jss::signature].asString(), signature);
        EXPECT_EQ(out[jss::blobs_v2][0u][jss::manifest].asString(), publisher.token.manifest);
        expectOk(out);
    }
}

TEST_F(ListSigningTest, append_requires_higher_sequence)
{
    // A server ignores a blob whose sequence is not above the one it holds,
    // so a list at or below any existing blob's sequence is refused.
    auto const appendError = [&](UnsignedList const& appended, json::Value const& existing) {
        return errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                appended,
                signList(appended, publisher.signingKey, publisher.token.validationSecret),
                2,
                existing,
                now);
        });
    };
    auto const v2 = signed2();
    EXPECT_EQ(
        appendError(list, v2),
        "The list to append has sequence 7; the document already holds sequence 7");
    auto const earlier = parseUnsignedList(unsignedListText(validators, 6, now + 100));
    EXPECT_EQ(
        appendError(earlier, v2),
        "The list to append has sequence 6; the document already holds sequence 7");

    // The highest sequence counts, wherever it is in the document
    auto const later = parseUnsignedList(unsignedListText(validators, 9, now + 300));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);
    auto doc = makeSignedList(
        publisher.token.manifest, publisher.manifest.masterKey, later, laterSig, 2, v2, now);
    std::swap(doc[jss::blobs_v2][0u], doc[jss::blobs_v2][1u]);
    auto const between = parseUnsignedList(unsignedListText(validators, 8, now + 200));
    EXPECT_EQ(
        appendError(between, doc),
        "The list to append has sequence 8; the document already holds sequence 9");
    auto const tenth = parseUnsignedList(unsignedListText(validators, 10, now + 400));
    EXPECT_EQ(appendError(tenth, doc), "");

    // A blob that is not a list has no sequence to compare
    std::string const notAList = "[]";
    auto broken = v2;
    broken[jss::blobs_v2][0u][jss::blob] = base64Encode(notAList);
    broken[jss::blobs_v2][0u][jss::signature] =
        strHex(sign(publisher.signingKey, publisher.token.validationSecret, makeSlice(notAList)));
    EXPECT_EQ(
        appendError(tenth, broken),
        "The list to append to holds an invalid blob: Not a JSON object");

    // A signed blob with a sequence but no expiration or validators fails the
    // checks an unsigned list gets, so its sequence never counts
    std::string const bareSequence = R"({"sequence": 999})";
    auto bare = v2;
    bare[jss::blobs_v2][0u][jss::blob] = base64Encode(bareSequence);
    bare[jss::blobs_v2][0u][jss::signature] = strHex(
        sign(publisher.signingKey, publisher.token.validationSecret, makeSlice(bareSequence)));
    EXPECT_EQ(
        appendError(tenth, bare),
        "The list to append to holds an invalid blob: \"expiration\" must be an integer from 1 to "
        "2147483647");
}

TEST_F(ListSigningTest, append_drops_expired_blobs)
{
    // A server ignores an expired blob and verify_list fails a document
    // holding one, so expired blobs are left out; their sequences still bound
    // the appended list's.
    auto const v2 = signed2();
    auto const at = list.expiration;
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 500));
    auto const appended = makeSignedList(
        publisher.token.manifest,
        publisher.manifest.masterKey,
        later,
        signList(later, publisher.signingKey, publisher.token.validationSecret),
        2,
        v2,
        at);
    ASSERT_EQ(appended[jss::blobs_v2].size(), 1u);
    EXPECT_EQ(appended[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(later.bytes));
    auto const report = verifyList(appended, std::nullopt, std::nullopt, at);
    EXPECT_TRUE(report["ok"].asBool()) << to_string(report);

    auto const again = parseUnsignedList(unsignedListText(validators, 7, now + 500));
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                again,
                signList(again, publisher.signingKey, publisher.token.validationSecret),
                2,
                v2,
                at);
        }),
        "The list to append has sequence 7; the document already holds sequence 7");
}

TEST_F(ListSigningTest, append_counts_only_unexpired_blobs)
{
    // The expired blobs are dropped before the append, so only the blobs a
    // server still reads count toward the limit of five.
    auto const old = signed2();
    auto const fresh = parseUnsignedList(unsignedListText(validators, 8, now + 500));
    auto const current = makeSignedList(
        publisher.token.manifest,
        publisher.manifest.masterKey,
        fresh,
        signList(fresh, publisher.signingKey, publisher.token.validationSecret),
        2,
        old,
        now);
    auto const& expired = current[jss::blobs_v2][0u];
    auto const& unexpired = current[jss::blobs_v2][1u];
    auto const at = list.expiration;
    auto const next = parseUnsignedList(unsignedListText(validators, 9, now + 600));
    auto const nextSig = signList(next, publisher.signingKey, publisher.token.validationSecret);

    // A document holding the given numbers of expired and unexpired blobs
    auto const documentOf = [&](unsigned expiredCount, unsigned unexpiredCount) {
        auto doc = old;
        doc[jss::blobs_v2] = json::Value(json::ValueType::Array);
        for (unsigned i = 0; i < expiredCount; ++i)
            doc[jss::blobs_v2].append(expired);
        for (unsigned i = 0; i < unexpiredCount; ++i)
            doc[jss::blobs_v2].append(unexpired);
        return doc;
    };
    auto const append = [&](json::Value const& doc) {
        return makeSignedList(
            publisher.token.manifest, publisher.manifest.masterKey, next, nextSig, 2, doc, at);
    };

    // Five expired blobs leave room for the appended one
    auto const fromExpired = append(documentOf(5, 0));
    EXPECT_EQ(fromExpired[jss::blobs_v2].size(), 1u);
    EXPECT_EQ(fromExpired[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(next.bytes));

    // Four blobs kept and the appended one fill the document
    auto const filled = append(documentOf(1, 4));
    EXPECT_EQ(filled[jss::blobs_v2].size(), 5u);
    EXPECT_EQ(filled[jss::blobs_v2][4u][jss::blob].asString(), base64Encode(next.bytes));

    // Five blobs kept leave no room
    EXPECT_EQ(
        errorOf([&] { append(documentOf(0, 5)); }), "The list to append to already holds 5 blobs");
}

TEST_F(ListSigningTest, append_refuses_malformed_documents)
{
    std::string const invalidToken = "The token holds an invalid manifest";
    std::string const notVersion2 = "The list to append to is not a version 2 list";
    std::string const anotherKey = "The list to append to belongs to another master key";
    std::string const invalidBlob = "The list to append to holds an invalid blob";
    auto const v2 = signed2();
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                later,
                laterSig,
                2,
                existing,
                now);
        });
    };

    // The token's manifest
    auto const master = generateKeyPair(KeyType::Ed25519, randomSeed());
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                "AAAA", publisher.manifest.masterKey, list, signature, 2, std::nullopt, now);
        }),
        invalidToken);
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                base64Encode(makeRevocation(master.first, master.second)),
                master.first,
                list,
                signature,
                2,
                std::nullopt,
                now);
        }),
        invalidToken);

    // The document's shape
    EXPECT_EQ(appendError(json::Value(json::ValueType::Array)), notVersion2);
    {
        auto doc = v2;
        doc.removeMember(jss::version);
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc[jss::version] = "2";
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc[jss::version] = 1;
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc.removeMember(jss::blobs_v2);
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2] = 5;
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc.removeMember(jss::manifest);
        EXPECT_EQ(appendError(doc), notVersion2);
    }
    {
        auto doc = v2;
        doc[jss::manifest] = 5;
        EXPECT_EQ(appendError(doc), notVersion2);
    }

    // The document's public_key
    {
        auto doc = v2;
        doc.removeMember(jss::public_key);
        EXPECT_EQ(appendError(doc), anotherKey);
    }
    {
        auto doc = v2;
        doc[jss::public_key] = 5;
        EXPECT_EQ(appendError(doc), anotherKey);
    }
    {
        auto doc = v2;
        doc[jss::public_key] = strHex(master.first);
        EXPECT_EQ(appendError(doc), anotherKey);
    }
    {
        auto doc = v2;
        std::string lower = strHex(publisher.manifest.masterKey);
        for (auto& c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        doc[jss::public_key] = lower;
        EXPECT_EQ(appendError(doc), "");
    }

    // The document's entries
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u] = 5;
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u].removeMember(jss::blob);
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::blob] = 5;
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u].removeMember(jss::signature);
        EXPECT_EQ(appendError(doc), invalidBlob);
    }
    {
        auto doc = v2;
        doc[jss::blobs_v2][0u][jss::signature] = 5;
        EXPECT_EQ(appendError(doc), invalidBlob);
    }

    // An entry manifest of the token's sequence with another signing key
    {
        auto const k1 = randomKeyPair(KeyType::Ed25519);
        auto const k2 = randomKeyPair(KeyType::Ed25519);
        auto const manifestA =
            base64Encode(makeManifest(master.first, master.second, k1.first, k1.second, 5));
        auto const manifestB =
            base64Encode(makeManifest(master.first, master.second, k2.first, k2.second, 5));
        json::Value doc(json::ValueType::Object);
        doc[jss::version] = 2;
        doc[jss::public_key] = strHex(master.first);
        doc[jss::manifest] = manifestA;
        doc[jss::blobs_v2] = json::Value(json::ValueType::Array);
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(list.bytes);
        entry[jss::signature] = signList(list, k2.first, k2.second);
        entry[jss::manifest] = manifestB;
        doc[jss::blobs_v2].append(entry);
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    manifestA,
                    master.first,
                    later,
                    signList(later, k1.first, k1.second),
                    2,
                    doc,
                    now);
            }),
            "The list to append to was signed under manifest sequence 5; append with a token "
            "whose manifest sequence is higher");
    }
}

TEST_F(ListSigningTest, append_refuses_blobs_under_an_older_manifest)
{
    // A server verifies every blob under the newest manifest it has seen, so a
    // token appending to a document under an older manifest of the same key
    // file is refused, not signed again.
    std::string const olderManifest =
        "The list to append to holds a blob under an older manifest; sign its lists again with "
        "this token, without --append";
    auto const v2 = signed2();
    SigningKeys rotated = publisher.keys;
    auto const token2 = rotated.createToken(KeyType::Ed25519);
    auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
    auto const signingKey2 = required(manifest2.signingKey);
    auto const sign2 = [&](std::string const& bytes) {
        return strHex(sign(signingKey2, token2.validationSecret, makeSlice(bytes)));
    };
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            std::ignore = makeSignedList(
                token2.manifest, manifest2.masterKey, later, sign2(later.bytes), 2, existing, now);
        });
    };

    EXPECT_EQ(appendError(v2), olderManifest);

    // The top-level manifest is the token's; one entry carries the older one
    // as its own
    json::Value doc(json::ValueType::Object);
    doc[jss::version] = 2;
    doc[jss::public_key] = strHex(manifest2.masterKey);
    doc[jss::manifest] = token2.manifest;
    doc[jss::blobs_v2] = json::Value(json::ValueType::Array);
    auto first = v2[jss::blobs_v2][0u];
    first[jss::manifest] = publisher.token.manifest;
    doc[jss::blobs_v2].append(first);
    EXPECT_EQ(appendError(doc), olderManifest);
}

TEST_F(ListSigningTest, append_reads_entry_manifests)
{
    auto const v2 = signed2();
    SigningKeys rotated = publisher.keys;
    auto const token2 = rotated.createToken(KeyType::Ed25519);
    auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
    auto const signingKey2 = required(manifest2.signingKey);
    auto const sign2 = [&](std::string const& bytes) {
        return strHex(sign(signingKey2, token2.validationSecret, makeSlice(bytes)));
    };
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const third = parseUnsignedList(unsignedListText(validators, 9, now + 400));
    std::string const olderManifest =
        "The list to append to holds a blob under an older manifest; sign its lists again with "
        "this token, without --append";

    // A server emitted this document under the first manifest and added a blob
    // carrying the second: the first token is refused for the newer entry
    // manifest, the second for the blob under the older top-level one.
    {
        auto doc = v2;
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] = sign2(later.bytes);
        entry[jss::manifest] = token2.manifest;
        doc[jss::blobs_v2].append(entry);
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    publisher.token.manifest,
                    publisher.manifest.masterKey,
                    third,
                    signList(third, publisher.signingKey, publisher.token.validationSecret),
                    2,
                    doc,
                    now);
            }),
            "The list to append to was signed under manifest sequence 2; append with a token "
            "whose manifest sequence is higher");
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    token2.manifest, manifest2.masterKey, third, sign2(third.bytes), 2, doc, now);
            }),
            olderManifest);
    }

    // The token's manifest padded past the size a server reads is not taken
    // as the token's, at the top level or in an entry, whose manifest the
    // new document would copy.
    {
        std::string const padded = publisher.token.manifest + std::string(400, '!');
        auto top = v2;
        top[jss::manifest] = padded;
        auto entry = v2;
        entry[jss::blobs_v2][0u][jss::manifest] = padded;
        for (auto const& doc : {top, entry})
        {
            EXPECT_EQ(
                errorOf([&] {
                    std::ignore = makeSignedList(
                        publisher.token.manifest,
                        publisher.manifest.masterKey,
                        later,
                        signList(later, publisher.signingKey, publisher.token.validationSecret),
                        2,
                        doc,
                        now);
                }),
                "The list to append to holds an invalid manifest");
        }
    }

    // The top-level manifest is the token's but one blob still carries the
    // older manifest it was signed under.
    {
        json::Value doc(json::ValueType::Object);
        doc[jss::version] = 2;
        doc[jss::public_key] = strHex(manifest2.masterKey);
        doc[jss::manifest] = token2.manifest;
        doc[jss::blobs_v2] = json::Value(json::ValueType::Array);
        auto first = v2[jss::blobs_v2][0u];
        first[jss::manifest] = publisher.token.manifest;
        doc[jss::blobs_v2].append(first);
        json::Value second(json::ValueType::Object);
        second[jss::blob] = base64Encode(later.bytes);
        second[jss::signature] = sign2(later.bytes);
        doc[jss::blobs_v2].append(second);
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    token2.manifest, manifest2.masterKey, third, sign2(third.bytes), 2, doc, now);
            }),
            olderManifest);
    }
}

TEST_F(ListSigningTest, append_verifies_blob_signatures)
{
    // Two blobs signed under the first manifest, the second one's signature
    // swapped for the first's: every server refuses it today.
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);
    auto doc = makeSignedList(
        publisher.token.manifest, publisher.manifest.masterKey, later, laterSig, 2, signed2(), now);
    doc[jss::blobs_v2][1u][jss::signature] = signature;

    auto const third = parseUnsignedList(unsignedListText(validators, 9, now + 400));
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                third,
                signList(third, publisher.signingKey, publisher.token.validationSecret),
                2,
                doc,
                now);
        }),
        "The list to append to holds a blob whose signature does not verify");

    // A rotated token is refused for the older manifest before any blob signature is checked
    SigningKeys rotated = publisher.keys;
    auto const token2 = rotated.createToken(KeyType::Ed25519);
    auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
    auto const signingKey2 = required(manifest2.signingKey);
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                token2.manifest,
                manifest2.masterKey,
                third,
                strHex(sign(signingKey2, token2.validationSecret, makeSlice(third.bytes))),
                2,
                doc,
                now);
        }),
        "The list to append to holds a blob under an older manifest; sign its lists again with "
        "this token, without --append");
}

TEST_F(ListSigningTest, append_refuses_manifest_of_another_master_key)
{
    std::string const anotherMaster =
        "The list to append to holds a manifest for another master key";
    SigningKeys rotated = publisher.keys;
    auto const token2 = rotated.createToken(KeyType::Ed25519);
    auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
    auto const signingKey2 = required(manifest2.signingKey);
    auto const sign2 = [&](std::string const& bytes) {
        return strHex(sign(signingKey2, token2.validationSecret, makeSlice(bytes)));
    };
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            std::ignore = makeSignedList(
                token2.manifest, manifest2.masterKey, later, sign2(later.bytes), 2, existing, now);
        });
    };

    // Another publisher's manifest at sequence 1, below the token's 2, so
    // the sequence check alone would take it for an older manifest of ours
    Publisher const other;
    {
        auto doc = signed2();
        doc[jss::blobs_v2][0u][jss::manifest] = other.token.manifest;
        EXPECT_EQ(appendError(doc), anotherMaster);
    }
    {
        auto doc = signed2();
        doc[jss::manifest] = other.token.manifest;
        EXPECT_EQ(appendError(doc), anotherMaster);
    }

    // A token whose manifest belongs to another master key than the list's,
    // appending and starting a new document of either version
    std::string const invalidToken = "The token holds an invalid manifest";
    EXPECT_EQ(
        errorOf([&] {
            std::ignore = makeSignedList(
                other.token.manifest,
                publisher.manifest.masterKey,
                later,
                sign2(later.bytes),
                2,
                signed2(),
                now);
        }),
        invalidToken);
    for (auto const version : {1u, 2u})
    {
        EXPECT_EQ(
            errorOf([&] {
                std::ignore = makeSignedList(
                    other.token.manifest,
                    publisher.manifest.masterKey,
                    later,
                    sign2(later.bytes),
                    version,
                    std::nullopt,
                    now);
            }),
            invalidToken);
    }

    // A revocation of the list's master key verifies but names no signing key
    {
        SigningKeys revoking = publisher.keys;
        auto doc = signed2();
        doc[jss::blobs_v2][0u][jss::manifest] = revoking.revoke();
        EXPECT_EQ(appendError(doc), "The list to append to holds an invalid manifest");
    }
}

TEST_F(ListSigningTest, verify_rejects)
{
    auto const good = signed1();

    {
        auto tampered = good;
        auto text = list.bytes;
        text.replace(text.find("\"sequence\":7"), 12, "\"sequence\":9");
        tampered[jss::blob] = base64Encode(text);
        expectError(tampered, "blob 0: the signature does not verify under the signing key");
    }
    expectError(good, "blob 0: expired", std::nullopt, std::nullopt, now + 100);
    {
        // A signed blob that lists a key twice
        auto const text = unsignedListText({validators[0], validators[0]}, 7, now + 100);
        auto const key = required(deserializeManifest(base64Decode(validators[0].manifest)));
        auto twice = good;
        twice[jss::blob] = base64Encode(text);
        twice[jss::signature] =
            strHex(sign(publisher.signingKey, publisher.token.validationSecret, makeSlice(text)));
        expectError(
            twice, "blob 0: \"validators\" lists " + strHex(key.masterKey) + " more than once");
    }
    {
        Publisher const other;
        auto wrong = good;
        wrong[jss::manifest] = other.token.manifest;
        expectError(wrong, "\"public_key\" is not the manifest's master key");
        expectError(
            good, "the master key is not the expected key", std::nullopt, other.manifest.masterKey);
    }
    {
        auto const roster = parseUnsignedList(unsignedListText(makeValidators(2), 1, now + 100));
        expectError(good, "blob 0: the validators differ from the expected list", roster);
    }
    expectError(json::Value(json::ValueType::Array), "the list is not a JSON object");
    for (auto const version : {0, 3})
    {
        auto bad = good;
        bad[jss::version] = version;
        expectError(bad, "\"version\" must be 1 or 2");
    }
    {
        auto bad = good;
        bad[jss::public_key] = 1;
        expectError(bad, R"("public_key" and "manifest" must be strings)");
    }
    {
        auto bad = good;
        bad[jss::manifest] = "AAAA";
        expectError(bad, "\"manifest\" does not deserialize and verify");
    }
    {
        SigningKeys revoked(KeyType::Ed25519);
        auto bad = good;
        bad[jss::manifest] = revoked.revoke();
        bad[jss::public_key] = strHex(revoked.publicKey());
        expectError(bad, "the publisher's master key is revoked");
    }
    {
        auto bad = good;
        bad[jss::blob] = base64Encode("{}");
        expectError(bad, "blob 0: \"sequence\" must be an integer from 1 to 2147483647");
    }
    {
        auto bad = good;
        bad[jss::blobs_v2] = json::Value(json::ValueType::Array);
        expectError(bad, R"(a version 1 list needs "blob" and "signature" and no "blobs_v2")");
    }

    auto const v2 = signed2();
    std::string const v2Shape =
        R"(a version 2 list needs 1 to 5 "blobs_v2" entries and no top-level "blob")";
    {
        auto bad = v2;
        bad[jss::blobs_v2] = json::Value(json::ValueType::Array);
        expectError(bad, v2Shape);
        bad = v2;
        bad[jss::blob] = "x";
        expectError(bad, v2Shape);
    }
    std::string const entryShape =
        "every \"blobs_v2\" entry needs \"blob\" and \"signature\" strings and an optional "
        "\"manifest\" string";
    {
        auto bad = v2;
        bad[jss::blobs_v2][0u].removeMember(jss::signature);
        expectError(bad, entryShape);
        bad = v2;
        bad[jss::blobs_v2][0u][jss::manifest] = 5;
        expectError(bad, entryShape);
    }
    {
        Publisher const other;
        auto bad = v2;
        bad[jss::blobs_v2][0u][jss::manifest] = other.token.manifest;
        expectError(bad, "blob 0: its \"manifest\" is not this publisher's");

        SigningKeys revoked = publisher.keys;
        bad[jss::blobs_v2][0u][jss::manifest] = revoked.revoke();
        expectError(bad, "blob 0: its \"manifest\" revokes the publisher's master key");

        // An entry carrying the publisher's own manifest changes nothing
        auto fine = v2;
        fine[jss::blobs_v2][0u][jss::manifest] = publisher.token.manifest;
        expectOk(fine);
    }
    {
        // An entry with a newer manifest moves the signing key for that blob and
        // the ones after it, as a server would.
        SigningKeys rotated = publisher.keys;
        auto const token2 = rotated.createToken(KeyType::Ed25519);
        auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
        auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] =
            signList(later, required(manifest2.signingKey), token2.validationSecret);
        entry[jss::manifest] = token2.manifest;
        auto newer = v2;
        newer[jss::blobs_v2].append(entry);
        auto const report = verifyList(newer, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["manifest_sequence"].asUInt(), 2u);

        // Placed first, it invalidates the blob signed under the older key
        auto reordered = v2;
        reordered[jss::blobs_v2] = json::Value(json::ValueType::Array);
        reordered[jss::blobs_v2].append(entry);
        reordered[jss::blobs_v2].append(v2[jss::blobs_v2][0u]);
        expectError(reordered, "blob 1: the signature does not verify under the signing key");
    }
    {
        // A first entry's older manifest is the one held, so its blob verifies under the older key
        SigningKeys rotated = publisher.keys;
        auto const token2 = rotated.createToken(KeyType::Ed25519);
        auto const manifest2 = required(deserializeManifest(base64Decode(token2.manifest)));
        ASSERT_EQ(manifest2.sequence, publisher.manifest.sequence + 1);
        auto older = v2;
        older[jss::manifest] = token2.manifest;
        older[jss::blobs_v2][0u][jss::manifest] = publisher.token.manifest;

        older[jss::blobs_v2][0u][jss::signature] =
            signList(list, required(manifest2.signingKey), token2.validationSecret);
        expectError(older, "blob 0: the signature does not verify under the signing key");

        older[jss::blobs_v2][0u][jss::signature] = signature;
        expectOk(older);
    }
    {
        // A manifest longer than a server reads is refused, at the top level and in an entry
        std::string const padded = publisher.token.manifest + std::string(400, '!');
        auto bad = good;
        bad[jss::manifest] = padded;
        expectError(bad, "\"manifest\" does not deserialize and verify");

        auto entry = v2;
        entry[jss::blobs_v2][0u][jss::manifest] = padded;
        expectError(entry, "blob 0: its \"manifest\" is not this publisher's");
    }
    {
        // The blob is parsed as a server parses it: trailing text after the object is
        // ignored, a comment between a name and its colon is not
        auto trailing = list;
        trailing.bytes += " x";
        auto ok = good;
        ok[jss::blob] = base64Encode(trailing.bytes);
        ok[jss::signature] =
            signList(trailing, publisher.signingKey, publisher.token.validationSecret);
        expectOk(ok);

        auto commented = list;
        auto const colon = commented.bytes.find(':');
        ASSERT_NE(colon, std::string::npos);
        commented.bytes.insert(colon, "/* c */");
        auto bad = good;
        bad[jss::blob] = base64Encode(commented.bytes);
        bad[jss::signature] =
            signList(commented, publisher.signingKey, publisher.token.validationSecret);
        expectError(bad, "blob 0: Not a JSON object");
    }

    // One case per operand of each shape check
    std::string const versionError = "\"version\" must be 1 or 2";
    std::string const stringsError = R"("public_key" and "manifest" must be strings)";
    std::string const v1Shape =
        R"(a version 1 list needs "blob" and "signature" and no "blobs_v2")";
    {
        auto bad = good;
        bad.removeMember(jss::version);
        expectError(bad, versionError);
        bad[jss::version] = "1";
        expectError(bad, versionError);
    }
    {
        auto bad = good;
        bad.removeMember(jss::public_key);
        expectError(bad, stringsError);
        bad = good;
        bad.removeMember(jss::manifest);
        expectError(bad, stringsError);
        bad = good;
        bad[jss::manifest] = 5;
        expectError(bad, stringsError);
    }
    {
        auto bad = good;
        bad[jss::public_key] = "zz";
        expectError(bad, "\"public_key\" is not the manifest's master key");
    }
    {
        auto bad = good;
        bad.removeMember(jss::blob);
        expectError(bad, v1Shape);
        bad = good;
        bad[jss::blob] = 5;
        expectError(bad, v1Shape);
        bad = good;
        bad.removeMember(jss::signature);
        expectError(bad, v1Shape);
        bad = good;
        bad[jss::signature] = 5;
        expectError(bad, v1Shape);
    }
    {
        auto bad = v2;
        bad.removeMember(jss::blobs_v2);
        expectError(bad, v2Shape);
        bad[jss::blobs_v2] = 5;
        expectError(bad, v2Shape);
        bad = v2;
        for (int i = 0; i < 5; ++i)
            bad[jss::blobs_v2].append(v2[jss::blobs_v2][0u]);
        ASSERT_EQ(bad[jss::blobs_v2].size(), 6u);
        expectError(bad, v2Shape);
        bad = v2;
        bad[jss::signature] = signature;
        expectError(bad, v2Shape);
    }
    {
        auto bad = v2;
        bad[jss::blobs_v2][0u] = 5;
        expectError(bad, entryShape);
        bad = v2;
        bad[jss::blobs_v2][0u].removeMember(jss::blob);
        expectError(bad, entryShape);
        bad = v2;
        bad[jss::blobs_v2][0u][jss::blob] = 5;
        expectError(bad, entryShape);
        bad = v2;
        bad[jss::blobs_v2][0u][jss::signature] = 5;
        expectError(bad, entryShape);
    }
    {
        auto bad = v2;
        bad[jss::blobs_v2][0u][jss::manifest] = "AAAA";
        expectError(bad, "blob 0: its \"manifest\" is not this publisher's");
    }
    {
        auto bad = good;
        bad[jss::signature] = "zz";
        expectError(bad, "blob 0: the signature does not verify under the signing key");
    }
    {
        // A manifest whose master signature was made with another secret deserializes but
        // does not verify
        auto const signing = randomKeyPair(KeyType::Ed25519);
        auto const forged = makeManifest(
            publisher.manifest.masterKey,
            randomSecretKey(),
            signing.first,
            signing.second,
            publisher.manifest.sequence);
        ASSERT_TRUE(deserializeManifest(forged).has_value());
        auto bad = good;
        bad[jss::manifest] = base64Encode(forged);
        expectError(bad, "\"manifest\" does not deserialize and verify");
    }
}

TEST_F(ListSigningTest, verify_reports_order)
{
    auto const v2 = signed2();
    auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300, now + 50));
    auto const laterSig = signList(later, publisher.signingKey, publisher.token.validationSecret);

    // A blob whose "effective" is after now still verifies, and the report
    // carries its effective time
    {
        auto const pending = makeSignedList(
            publisher.token.manifest, publisher.manifest.masterKey, later, laterSig, 2, v2, now);
        ASSERT_EQ(pending[jss::blobs_v2].size(), 2u);
        auto const report = verifyList(pending, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["blobs"][1u][jss::effective].asUInt(), now + 50);
    }

    // Blob sequences 8 then 7 are out of order
    {
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] = laterSig;
        auto reversed = v2;
        reversed[jss::blobs_v2] = json::Value(json::ValueType::Array);
        reversed[jss::blobs_v2].append(entry);
        reversed[jss::blobs_v2].append(v2[jss::blobs_v2][0u]);
        expectError(reversed, "blob 1: \"sequence\" is not above blob 0's");

        // The same sequence twice is not above either
        auto repeated = v2;
        repeated[jss::blobs_v2].append(v2[jss::blobs_v2][0u]);
        expectError(repeated, "blob 1: \"sequence\" is not above blob 0's");
    }
}

TEST_F(ListSigningTest, boundaries)
{
    // A blob is expired at its expiration time
    {
        auto const report = verifyList(signed1(), std::nullopt, std::nullopt, list.expiration);
        EXPECT_FALSE(report["ok"].asBool()) << to_string(report);
        EXPECT_TRUE(report["blobs"][0u]["expired"].asBool()) << to_string(report);
        expectError(signed1(), "blob 0: expired", std::nullopt, std::nullopt, list.expiration);
    }

    // A version 2 document of exactly the most blobs verifies
    {
        auto doc = signed2();
        for (std::uint32_t sequence = 8; sequence <= 11; ++sequence)
        {
            auto const next = parseUnsignedList(unsignedListText(validators, sequence, now + 300));
            doc = makeSignedList(
                publisher.token.manifest,
                publisher.manifest.masterKey,
                next,
                signList(next, publisher.signingKey, publisher.token.validationSecret),
                2,
                doc,
                now);
        }
        ASSERT_EQ(doc[jss::blobs_v2].size(), 5u);
        expectOk(doc);
    }

    // "effective" may be 0 and not below it
    ASSERT_EQ(errorOfParse(unsignedListText(validators, 5, 1000, 0)), "");
    EXPECT_EQ(parseUnsignedList(unsignedListText(validators, 5, 1000, 0)).effective, 0u);
    EXPECT_EQ(
        errorOfParse(
            "{\"sequence\": 1, \"effective\": -1, \"expiration\": 1000, \"validators\": []}"),
        "\"effective\" must be an integer from 0 to 2147483647");

    // An entry manifest of the held manifest's sequence does not replace it
    {
        auto const master = generateKeyPair(KeyType::Ed25519, randomSeed());
        auto const k1 = randomKeyPair(KeyType::Ed25519);
        auto const k2 = randomKeyPair(KeyType::Ed25519);
        auto const manifestA =
            base64Encode(makeManifest(master.first, master.second, k1.first, k1.second, 5));
        auto const manifestB =
            base64Encode(makeManifest(master.first, master.second, k2.first, k2.second, 5));
        auto const later = parseUnsignedList(unsignedListText(validators, 8, now + 300));

        json::Value doc(json::ValueType::Object);
        doc[jss::version] = 2;
        doc[jss::public_key] = strHex(master.first);
        doc[jss::manifest] = manifestA;
        doc[jss::blobs_v2] = json::Value(json::ValueType::Array);
        json::Value first(json::ValueType::Object);
        first[jss::blob] = base64Encode(list.bytes);
        first[jss::signature] = signList(list, k1.first, k1.second);
        doc[jss::blobs_v2].append(first);
        json::Value second(json::ValueType::Object);
        second[jss::blob] = base64Encode(later.bytes);
        second[jss::signature] = signList(later, k1.first, k1.second);
        second[jss::manifest] = manifestB;
        doc[jss::blobs_v2].append(second);

        auto const report = verifyList(doc, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["signing_key"].asString(), strHex(k1.first));
    }

    // Version 2 without a document to append to holds exactly the new blob
    {
        auto const v2 = signed2();
        ASSERT_TRUE(v2[jss::blobs_v2].isArray());
        ASSERT_EQ(v2[jss::blobs_v2].size(), 1u);
        EXPECT_EQ(v2[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(list.bytes));
        EXPECT_EQ(v2[jss::blobs_v2][0u][jss::signature].asString(), signature);
        EXPECT_FALSE(v2[jss::blobs_v2][0u].isMember(jss::manifest));
    }
}

}  // namespace xrpl::tools::test
