#include <tools/validator-keys/ListSigning.h>

#include <tools/validator-keys/Commands.h>
#include <tools/validator-keys/Files.h>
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

#include <Fixtures.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xrpl::tools::test {

namespace {

constexpr std::string_view kNotObject = "Not a JSON object";
constexpr std::string_view kBelowNewest =
    "blob 0: its manifest has sequence 1, below the document's newest, 2; a server that holds "
    "the newest refuses the blob";

// The characters added to a manifest to make it longer than a server reads.
constexpr std::size_t kManifestPadding = 400;

// One case of a table of malformed documents: a change to a good document and
// the error the changed document gets.
struct DocumentCase
{
    // What the case changes, for the trace of a failure.
    std::string_view name;
    // The good document the case changes.
    json::Value const* base;
    // Makes the change.
    std::function<void(json::Value&)> mutate;
    std::string_view expected;
};

// A publisher: a master key and a token carrying an ed25519 signing key.
struct Publisher
{
    SigningKeys keys;
    ValidatorToken token;
    Manifest manifest;
    PublicKey signingKey;

    // Takes the next token of @p masterKeys: the first one of a new master
    // key when none is given.
    explicit Publisher(SigningKeys masterKeys = SigningKeys(KeyType::Ed25519))
        : keys(std::move(masterKeys))
        , token(required(keys.createToken(KeyType::Ed25519)))
        , manifest(required(deserializeManifest(base64Decode(token.manifest))))
        , signingKey(required(manifest.signingKey))
    {
    }

    // This publisher after its signing key rotates: the same master key with
    // its next token.
    [[nodiscard]] Publisher
    rotated() const
    {
        return Publisher(keys);
    }

    // The signing key's signature of @p bytes, as hex.
    [[nodiscard]] std::string
    sign(std::string_view bytes) const
    {
        return signatureHex(makeSlice(bytes), signingKey, token.validationSecret);
    }
};

struct ListSigningTest : ::testing::Test
{
    Publisher const publisher;
    std::vector<ValidatorToken> const validators = makeValidators(3);
    std::uint32_t const now = 1000;
    UnsignedList const list =
        required(parseUnsignedList(unsignedListText(validators, 7, now + 100)));
    std::string const signature = publisher.sign(list.bytes);

    [[nodiscard]] json::Value
    signed1() const
    {
        return required(
            makeSignedList(publisher.manifest, list, signature, kListVersion1, std::nullopt, now));
    }

    [[nodiscard]] json::Value
    signed2() const
    {
        return required(
            makeSignedList(publisher.manifest, list, signature, kListVersion2, std::nullopt, now));
    }

    [[nodiscard]] static std::string
    errorOfParse(std::string const& text)
    {
        return errorOf([&] { return parseUnsignedList(text); });
    }

    std::string const version2Shape = std::format(
        R"(a version 2 list needs 1 to {} "blobs_v2" entries and no top-level "blob")",
        kMaxBlobs);
    std::string const entryShape =
        "every \"blobs_v2\" entry needs \"blob\" and \"signature\" strings and an optional "
        "\"manifest\" string";

    // Verifies and expects @p error among the report's errors.
    void
    expectError(
        json::Value const& document,
        std::string_view error,
        std::optional<UnsignedList> const& roster = std::nullopt,
        std::optional<PublicKey> const& key = std::nullopt,
        std::optional<std::uint32_t> at = std::nullopt) const
    {
        auto const report = verifyList(document, roster, key, at.value_or(now));
        EXPECT_FALSE(report["ok"].asBool());
        EXPECT_TRUE(reportsError(report, error)) << to_string(report);
    }

    void
    expectOk(json::Value const& document) const
    {
        auto const report = verifyList(document, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
    }
};

}  // namespace

TEST_F(ListSigningTest, parse_unsigned_list)
{
    {
        auto const parsed = required(parseUnsignedList(unsignedListText(validators, 5, 1000, 500)));
        EXPECT_EQ(parsed.sequence, 5u);
        EXPECT_EQ(parsed.expiration, 1000u);
        EXPECT_EQ(parsed.effective, 500u);
        EXPECT_EQ(parsed.validators.size(), validators.size());
        EXPECT_EQ(
            parsed.validators[0],
            required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey);
    }
    {
        // The signed bytes are the list as json::to_string writes it, so the
        // layout and comments of the file do not reach the blob.
        auto const text = unsignedListText(validators, 5, 1000);
        auto const parsed = required(parseUnsignedList(text));
        EXPECT_FALSE(parsed.effective);
        EXPECT_TRUE(parsed.bytes.starts_with(R"({"expiration":1000,"sequence":5,"validators":[{)"))
            << parsed.bytes;

        std::string crlf = "// list\r\n";
        for (char const character : text)
        {
            if (character == '\n')
            {
                crlf += "\r\n";
            }
            else
            {
                crlf += character;
            }
        }
        EXPECT_EQ(required(parseUnsignedList(crlf)).bytes, parsed.bytes);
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
                std::format(
                    R"({{"sequence": 1, "expiration": 1000, "validators": )"
                    R"([{{"validation_public_key": "{}"}}]}})",
                    bad)),
            std::format("\"validation_public_key\" is not a hex public key: {}", bad));
    }
    {
        // A small-order Ed25519 key is not a key a list can hold.
        auto const weak = strHex(makeSlice(kEd25519SmallOrderPoints[0]));
        EXPECT_EQ(
            errorOfParse(
                std::format(
                    R"({{"sequence": 1, "expiration": 1000, "validators": )"
                    R"([{{"validation_public_key": "{}"}}]}})",
                    weak)),
            std::format("\"validation_public_key\" is not a hex public key: {}", weak));
    }
    {
        auto const key =
            strHex(required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey);
        auto const other =
            strHex(required(deserializeManifest(base64Decode(validators[1].manifest))).masterKey);
        auto const entry = [](std::string const& listed, std::string const& manifest) {
            return std::format(
                R"({{"sequence": 1, "expiration": 1000, "validators": )"
                R"([{{"validation_public_key": "{}", "manifest": {}}}]}})",
                listed,
                manifest);
        };
        EXPECT_EQ(
            errorOfParse(entry(other, std::format("\"{}\"", validators[0].manifest))),
            std::format("\"manifest\" belongs to another key than {}", other));
        EXPECT_EQ(
            errorOfParse(entry(key, "\"AAAA\"")),
            std::format("\"manifest\" does not verify for {}", key));
        EXPECT_EQ(
            errorOfParse(entry(key, "5")),
            std::format("\"manifest\" must be a base64 string for {}", key));
    }
}

TEST_F(ListSigningTest, unsigned_list_edges)
{
    // A list with @p members after its "expiration".
    auto const listWith = [](std::string_view members) {
        return std::format(R"({{"sequence": 1, "expiration": 1000{}}})", members);
    };
    std::string const validatorsError = "\"validators\" must be a non-empty array";
    EXPECT_EQ(errorOfParse(listWith("")), validatorsError);
    EXPECT_EQ(errorOfParse(listWith(R"(, "validators": 5)")), validatorsError);

    std::string const keyError = "every validator needs a \"validation_public_key\" string";
    EXPECT_EQ(errorOfParse(listWith(R"(, "validators": [5])")), keyError);
    EXPECT_EQ(
        errorOfParse(listWith(R"(, "validators": [{"validation_public_key": 5}])")), keyError);

    auto const key = required(deserializeManifest(base64Decode(validators[0].manifest))).masterKey;
    auto const entry = std::format(R"({{"validation_public_key": "{}"}})", strHex(key));
    auto const parsed =
        required(parseUnsignedList(listWith(std::format(R"(, "validators": [{}])", entry))));
    ASSERT_EQ(parsed.validators.size(), 1u);
    EXPECT_EQ(parsed.validators[0], key);

    // A key listed twice would count its publisher twice on a server.
    EXPECT_EQ(
        errorOfParse(listWith(std::format(R"(, "validators": [{}, {}])", entry, entry))),
        std::format("\"validators\" lists {} more than once", strHex(key)));

    // A manifest of exactly the most base64 characters is read, one more is not.
    auto const entryWith = [&](std::string const& manifest) {
        return listWith(
            std::format(
                R"(, "validators": [{{"validation_public_key": "{}", "manifest": "{}"}}])",
                strHex(key),
                manifest));
    };
    auto const& real = validators[0].manifest;
    ASSERT_LT(real.size(), kMaxManifestBase64);
    EXPECT_EQ(errorOfParse(entryWith(std::format("{:=<{}}", real, kMaxManifestBase64))), "");
    EXPECT_EQ(
        errorOfParse(entryWith(std::format("{:=<{}}", real, kMaxManifestBase64 + 1))),
        std::format("\"manifest\" does not verify for {}", strHex(key)));
}

TEST_F(ListSigningTest, files)
{
    TempDir const dir;

    // A token file as create_token writes it: header, comment, 72-character lines.
    auto const tokenFile = std::filesystem::path(dir.file("token.txt"));
    {
        std::string text = std::format(
            "# validator public key: {}\n\n[validator_token]\n",
            toBase58(TokenType::NodePublic, publisher.keys.publicKey()));
        auto const body = tokenToBase64(publisher.token);
        for (std::size_t offset = 0; offset < body.size(); offset += kBlockLineLength)
        {
            std::format_to(std::back_inserter(text), "{}\n", body.substr(offset, kBlockLineLength));
        }
        writeFile(tokenFile, text);
    }
    auto const token = required(loadTokenFile(tokenFile));
    EXPECT_EQ(token.manifest, publisher.token.manifest);
    EXPECT_EQ(strHex(token.validationSecret), strHex(publisher.token.validationSecret));

    auto const manifestFile = std::filesystem::path(dir.file("manifest.txt"));
    writeFile(manifestFile, std::format("# publisher manifest\n{}\n", publisher.token.manifest));
    auto const manifest = required(loadManifestFile(manifestFile));
    EXPECT_EQ(manifest.masterKey, publisher.manifest.masterKey);
    EXPECT_EQ(manifest.signingKey, publisher.manifest.signingKey);

    EXPECT_EQ(
        errorOf([&] { return loadTokenFile(manifestFile); }),
        std::format("Not a validator token: {}", manifestFile.string()));
    auto const bad = std::filesystem::path(dir.file("bad-manifest.txt"));
    writeFile(bad, "AAAA\n");
    EXPECT_EQ(
        errorOf([&] { return loadManifestFile(bad); }),
        std::format("Not a valid manifest: {}", bad.string()));
    auto const missing = std::filesystem::path(dir.file("missing.txt"));
    EXPECT_EQ(
        errorOf([&] { return loadManifestFile(missing); }),
        fileError("Failed to open file", missing, ENOENT));

    auto const listFile = std::filesystem::path(dir.file("unsigned.json"));
    writeFile(listFile, unsignedListText(validators, 3, 5000));
    EXPECT_EQ(required(loadUnsignedList(listFile)).sequence, 3u);
}

TEST_F(ListSigningTest, oversized_files)
{
    TempDir const dir;

    auto const listFile = std::filesystem::path(dir.file("unsigned.json"));
    writeFile(listFile, std::string(kMaxFileBytes + 1, ' '));
    EXPECT_EQ(
        errorOf([&] { return loadUnsignedList(listFile); }),
        std::format("File is larger than {} bytes: {}", kMaxFileBytes, listFile.string()));
}

TEST_F(ListSigningTest, sign_and_verify_version_1)
{
    auto const version1List = signed1();
    EXPECT_EQ(version1List[jss::version].asUInt(), kListVersion1);
    EXPECT_EQ(version1List[jss::public_key].asString(), strHex(publisher.manifest.masterKey));
    EXPECT_EQ(version1List[jss::manifest].asString(), publisher.token.manifest);
    EXPECT_EQ(base64Decode(version1List[jss::blob].asString()), list.bytes);
    EXPECT_EQ(version1List[jss::signature].asString(), signature);

    auto const report = verifyList(version1List, list, publisher.manifest.masterKey, now);
    EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
    EXPECT_EQ(report["blobs"].size(), 1u);
    EXPECT_EQ(report["blobs"][0u][jss::sequence].asUInt(), 7u);
    EXPECT_EQ(report["blobs"][0u][jss::validators].asUInt(), validators.size());
    EXPECT_FALSE(report["blobs"][0u]["expired"].asBool());
    EXPECT_EQ(report["manifest_sequence"].asUInt(), 1u);
    EXPECT_EQ(report["signing_key"].asString(), strHex(publisher.signingKey));

    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(publisher.manifest, list, signature, 3, std::nullopt, now);
        }),
        "Unsupported list version");
}

TEST_F(ListSigningTest, sign_refuses_expired_list)
{
    auto const signAt = [&](std::uint32_t time) {
        return makeSignedList(
            publisher.manifest, list, signature, kListVersion1, std::nullopt, time);
    };

    EXPECT_EQ(errorOf([&] { return signAt(list.expiration); }), kExpiredList);
    EXPECT_EQ(errorOf([&] { return signAt(list.expiration - 1); }), "");
    EXPECT_EQ(required(signAt(list.expiration - 1))[jss::signature].asString(), signature);

    EXPECT_EQ(errorOf([&] { return requireUnexpired(list, list.expiration); }), kExpiredList);
    EXPECT_EQ(errorOf([&] { return requireUnexpired(list, list.expiration - 1); }), "");
}

TEST_F(ListSigningTest, sign_and_verify_version_2)
{
    auto const version2List = signed2();
    EXPECT_EQ(version2List[jss::version].asUInt(), kListVersion2);
    EXPECT_EQ(version2List[jss::blobs_v2].size(), 1u);
    EXPECT_FALSE(version2List.isMember(jss::blob));
    expectOk(version2List);

    // A second blob appended under the same manifest.
    auto const later =
        required(parseUnsignedList(unsignedListText(validators, 8, now + 300, now + 200)));
    auto const laterSignature = publisher.sign(later.bytes);
    auto const appendedList = required(makeSignedList(
        publisher.manifest, later, laterSignature, kListVersion2, version2List, now));
    EXPECT_EQ(appendedList[jss::blobs_v2].size(), 2u);
    EXPECT_EQ(appendedList[jss::blobs_v2][0u][jss::signature].asString(), signature);
    {
        auto const report = verifyList(appendedList, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["blobs"][1u][jss::effective].asUInt(), now + 200);
    }

    // A manifest string that decodes to the token's bytes is the token's.
    {
        auto aliased = version2List;
        aliased[jss::manifest] = std::format("{}!", publisher.token.manifest);
        auto const appendedToAliased = required(
            makeSignedList(publisher.manifest, later, laterSignature, kListVersion2, aliased, now));
        EXPECT_EQ(appendedToAliased[jss::blobs_v2].size(), 2u);
    }

    // A list signed with a rotated token verifies under that token's manifest.
    auto const rotated = publisher.rotated();
    auto const third =
        required(parseUnsignedList(unsignedListText(validators, 9, now + 400, now + 350)));
    auto const rotatedList = required(makeSignedList(
        rotated.manifest, third, rotated.sign(third.bytes), kListVersion2, std::nullopt, now));
    {
        auto const report = verifyList(rotatedList, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["manifest_sequence"].asUInt(), 2u);
        EXPECT_EQ(report["signing_key"].asString(), strHex(rotated.signingKey));
    }

    // Appending under the older token would downgrade the published manifest.
    auto const fourth = required(parseUnsignedList(unsignedListText(validators, 10, now + 500)));
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                publisher.manifest,
                fourth,
                publisher.sign(fourth.bytes),
                kListVersion2,
                rotatedList,
                now);
        }),
        "The list to append to was signed under manifest sequence 2; append with a token whose "
        "manifest sequence is higher");

    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                publisher.manifest, list, signature, kListVersion1, version2List, now);
        }),
        "A version 1 list holds one blob; use version 2 to append");
}

TEST_F(ListSigningTest, append_checks_entries)
{
    auto const version2List = signed2();
    std::string const invalidBlob = "The list to append to holds an invalid blob";
    std::string const invalidManifest = "The list to append to holds an invalid manifest";
    std::string const badSignature =
        "The list to append to holds a blob whose signature does not verify";
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const laterSignature = publisher.sign(later.bytes);
    auto const append = [&](json::Value const& existing) {
        return makeSignedList(
            publisher.manifest, later, laterSignature, kListVersion2, existing, now);
    };
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] { return append(existing); });
    };

    // Malformed entries.
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::blob] = "not base64!";
        EXPECT_EQ(appendError(document), invalidBlob);
    }
    {
        // Not canonical: the decoder drops the extra padding.
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::blob] =
            std::format("{}=", version2List[jss::blobs_v2][0u][jss::blob].asString());
        EXPECT_EQ(appendError(document), invalidBlob);
    }
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::signature] = "zz";
        EXPECT_EQ(appendError(document), invalidBlob);
    }
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::manifest] = 5;
        EXPECT_EQ(appendError(document), invalidBlob);
    }
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::manifest] = "AAAA";
        EXPECT_EQ(appendError(document), invalidManifest);
    }
    {
        auto document = version2List;
        document[jss::manifest] = "AAAA";
        EXPECT_EQ(appendError(document), invalidManifest);
    }

    // A signature or a blob changed under the same manifest.
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::signature] = laterSignature;
        EXPECT_EQ(appendError(document), badSignature);
    }
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::blob] = base64Encode(later.bytes);
        EXPECT_EQ(appendError(document), badSignature);
    }

    // An entry carrying the token's manifest is verified and copied as it is.
    {
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::manifest] = publisher.token.manifest;
        auto const out = required(append(document));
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
            return makeSignedList(
                publisher.manifest,
                appended,
                publisher.sign(appended.bytes),
                kListVersion2,
                existing,
                now);
        });
    };
    auto const version2List = signed2();
    EXPECT_EQ(
        appendError(list, version2List),
        "The list to append has sequence 7; the document already holds sequence 7");
    auto const earlier = required(parseUnsignedList(unsignedListText(validators, 6, now + 100)));
    EXPECT_EQ(
        appendError(earlier, version2List),
        "The list to append has sequence 6; the document already holds sequence 7");

    // The highest sequence counts, wherever it is in the document.
    auto const later = required(parseUnsignedList(unsignedListText(validators, 9, now + 300)));
    auto const laterSignature = publisher.sign(later.bytes);
    auto document = required(makeSignedList(
        publisher.manifest, later, laterSignature, kListVersion2, version2List, now));
    std::swap(document[jss::blobs_v2][0u], document[jss::blobs_v2][1u]);
    auto const between = required(parseUnsignedList(unsignedListText(validators, 8, now + 200)));
    EXPECT_EQ(
        appendError(between, document),
        "The list to append has sequence 8; the document already holds sequence 9");
    auto const tenth = required(parseUnsignedList(unsignedListText(validators, 10, now + 400)));
    EXPECT_EQ(appendError(tenth, document), "");

    // A blob that is not a list has no sequence to compare.
    std::string const notAList = "[]";
    auto broken = version2List;
    broken[jss::blobs_v2][0u][jss::blob] = base64Encode(notAList);
    broken[jss::blobs_v2][0u][jss::signature] = publisher.sign(notAList);
    EXPECT_EQ(
        appendError(tenth, broken),
        "The list to append to holds an invalid blob: Not a JSON object");

    // A signed blob with a sequence but no expiration or validators fails the
    // checks an unsigned list gets, so its sequence never counts.
    std::string const bareSequence = R"({"sequence": 999})";
    auto bare = version2List;
    bare[jss::blobs_v2][0u][jss::blob] = base64Encode(bareSequence);
    bare[jss::blobs_v2][0u][jss::signature] = publisher.sign(bareSequence);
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
    auto const version2List = signed2();
    auto const at = list.expiration;
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 500)));
    auto const appended = required(makeSignedList(
        publisher.manifest, later, publisher.sign(later.bytes), kListVersion2, version2List, at));
    ASSERT_EQ(appended[jss::blobs_v2].size(), 1u);
    EXPECT_EQ(appended[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(later.bytes));
    auto const report = verifyList(appended, std::nullopt, std::nullopt, at);
    EXPECT_TRUE(report["ok"].asBool()) << to_string(report);

    auto const again = required(parseUnsignedList(unsignedListText(validators, 7, now + 500)));
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                publisher.manifest,
                again,
                publisher.sign(again.bytes),
                kListVersion2,
                version2List,
                at);
        }),
        "The list to append has sequence 7; the document already holds sequence 7");
}

TEST_F(ListSigningTest, append_counts_only_unexpired_blobs)
{
    // The expired blobs are dropped before the append, so only the blobs a
    // server still reads count toward the limit of five.
    auto const old = signed2();
    auto const fresh = required(parseUnsignedList(unsignedListText(validators, 8, now + 500)));
    auto const current = required(makeSignedList(
        publisher.manifest, fresh, publisher.sign(fresh.bytes), kListVersion2, old, now));
    auto const& expired = current[jss::blobs_v2][0u];
    auto const& unexpired = current[jss::blobs_v2][1u];
    auto const at = list.expiration;
    auto const next = required(parseUnsignedList(unsignedListText(validators, 9, now + 600)));
    auto const nextSignature = publisher.sign(next.bytes);

    // A document holding the given numbers of expired and unexpired blobs.
    auto const documentOf = [&](std::size_t expiredCount, std::size_t unexpiredCount) {
        auto document = old;
        document[jss::blobs_v2] = json::Value(json::ValueType::Array);
        for (std::size_t added = 0; added < expiredCount; ++added)
            document[jss::blobs_v2].append(expired);
        for (std::size_t added = 0; added < unexpiredCount; ++added)
            document[jss::blobs_v2].append(unexpired);
        return document;
    };
    auto const append = [&](json::Value const& document) {
        return makeSignedList(publisher.manifest, next, nextSignature, kListVersion2, document, at);
    };

    // Five expired blobs leave room for the appended one.
    auto const fromExpired = required(append(documentOf(kMaxBlobs, 0)));
    EXPECT_EQ(fromExpired[jss::blobs_v2].size(), 1u);
    EXPECT_EQ(fromExpired[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(next.bytes));

    // Four blobs kept and the appended one fill the document.
    auto const filled = required(append(documentOf(1, kMaxBlobs - 1)));
    ASSERT_EQ(filled[jss::blobs_v2].size(), kMaxBlobs);
    EXPECT_EQ(
        filled[jss::blobs_v2][filled[jss::blobs_v2].size() - 1][jss::blob].asString(),
        base64Encode(next.bytes));

    // Five blobs kept leave no room.
    EXPECT_EQ(
        errorOf([&] { return append(documentOf(0, kMaxBlobs)); }),
        std::format("The list to append to already holds {} blobs", kMaxBlobs));
}

TEST_F(ListSigningTest, append_refuses_malformed_documents)
{
    std::string const invalidToken = "The token holds an invalid manifest";
    std::string const notVersion2 = "The list to append to is not a version 2 list";
    std::string const anotherKey = "The list to append to belongs to another master key";
    std::string const invalidBlob = "The list to append to holds an invalid blob";
    auto const version2List = signed2();
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const laterSignature = publisher.sign(later.bytes);
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            return makeSignedList(
                publisher.manifest, later, laterSignature, kListVersion2, existing, now);
        });
    };

    // The token's manifest: a revocation names no signing key.
    auto const master = generateKeyPair(KeyType::Ed25519, randomSeed());
    auto const revocation = required(SigningKeys(KeyType::Ed25519, master.second, 0).revoke());
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                required(deserializeManifest(base64Decode(revocation))),
                list,
                signature,
                kListVersion2,
                std::nullopt,
                now);
        }),
        invalidToken);

    // The document's shape.
    EXPECT_EQ(appendError(json::Value(json::ValueType::Array)), notVersion2);

    // One change to a good document in each case.
    std::vector<DocumentCase> const cases{
        // The document's shape.
        {
            .name = "no version",
            .base = &version2List,
            .mutate = [](json::Value& document) { document.removeMember(jss::version); },
            .expected = notVersion2,
        },
        {
            .name = "version as a string",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::version] = "2"; },
            .expected = notVersion2,
        },
        {
            .name = "version 1",
            .base = &version2List,
            .mutate =
                [](json::Value& document) {
                    document[jss::version] = static_cast<int>(kListVersion1);
                },
            .expected = notVersion2,
        },
        {
            .name = "no blobs_v2",
            .base = &version2List,
            .mutate = [](json::Value& document) { document.removeMember(jss::blobs_v2); },
            .expected = notVersion2,
        },
        {
            .name = "blobs_v2 that is not an array",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2] = 5; },
            .expected = notVersion2,
        },
        {
            .name = "no manifest",
            .base = &version2List,
            .mutate = [](json::Value& document) { document.removeMember(jss::manifest); },
            .expected = notVersion2,
        },
        {
            .name = "manifest that is not a string",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::manifest] = 5; },
            .expected = notVersion2,
        },
        // The document's public_key.
        {
            .name = "no public_key",
            .base = &version2List,
            .mutate = [](json::Value& document) { document.removeMember(jss::public_key); },
            .expected = anotherKey,
        },
        {
            .name = "public_key that is not a string",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::public_key] = 5; },
            .expected = anotherKey,
        },
        {
            .name = "public_key of another master key",
            .base = &version2List,
            .mutate =
                [&](json::Value& document) { document[jss::public_key] = strHex(master.first); },
            .expected = anotherKey,
        },
        {
            .name = "public_key in lowercase",
            .base = &version2List,
            .mutate =
                [&](json::Value& document) {
                    std::string lower = strHex(publisher.manifest.masterKey);
                    std::ranges::transform(lower, lower.begin(), [](unsigned char character) {
                        return static_cast<char>(std::tolower(character));
                    });
                    document[jss::public_key] = lower;
                },
            .expected = "",
        },
        // The document's entries.
        {
            .name = "entry that is not an object",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2][0u] = 5; },
            .expected = invalidBlob,
        },
        {
            .name = "entry without a blob",
            .base = &version2List,
            .mutate =
                [](json::Value& document) { document[jss::blobs_v2][0u].removeMember(jss::blob); },
            .expected = invalidBlob,
        },
        {
            .name = "entry blob that is not a string",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2][0u][jss::blob] = 5; },
            .expected = invalidBlob,
        },
        {
            .name = "entry without a signature",
            .base = &version2List,
            .mutate =
                [](json::Value& document) {
                    document[jss::blobs_v2][0u].removeMember(jss::signature);
                },
            .expected = invalidBlob,
        },
        {
            .name = "entry signature that is not a string",
            .base = &version2List,
            .mutate =
                [](json::Value& document) { document[jss::blobs_v2][0u][jss::signature] = 5; },
            .expected = invalidBlob,
        },
    };
    for (auto const& [name, base, mutate, expected] : cases)
    {
        SCOPED_TRACE(name);
        auto document = *base;
        mutate(document);
        EXPECT_EQ(appendError(document), expected);
    }
}

TEST_F(ListSigningTest, two_manifests_of_one_sequence)
{
    // The top-level manifest and the second blob's own have one sequence and
    // different signing keys: a server keeps whichever it saw first.
    auto const master = randomKeyPair(KeyType::Ed25519);
    auto const topSigning = randomKeyPair(KeyType::Ed25519);
    auto const otherSigning = randomKeyPair(KeyType::Ed25519);
    auto const top =
        makeManifest(master.first, master.second, topSigning.first, topSigning.second, 5);
    auto const other =
        makeManifest(master.first, master.second, otherSigning.first, otherSigning.second, 5);
    auto const topSignature = [&](UnsignedList const& signedList) {
        return signatureHex(makeSlice(signedList.bytes), topSigning.first, topSigning.second);
    };
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));

    json::Value document(json::ValueType::Object);
    document[jss::version] = static_cast<int>(kListVersion2);
    document[jss::public_key] = strHex(master.first);
    document[jss::manifest] = base64Encode(top);
    document[jss::blobs_v2] = json::Value(json::ValueType::Array);
    json::Value first(json::ValueType::Object);
    first[jss::blob] = base64Encode(list.bytes);
    first[jss::signature] = topSignature(list);
    document[jss::blobs_v2].append(first);
    json::Value second(json::ValueType::Object);
    second[jss::blob] = base64Encode(later.bytes);
    second[jss::signature] = topSignature(later);
    second[jss::manifest] = base64Encode(other);
    document[jss::blobs_v2].append(second);

    // `verify_list` refuses the document.
    expectError(
        document, "blob 1: its manifest has sequence 5, as another manifest of the document has");
    EXPECT_EQ(
        verifyList(document, std::nullopt, std::nullopt, now)["signing_key"].asString(),
        strHex(topSigning.first));

    // `sign_list` refuses to append to it with the top-level manifest's token.
    auto const third = required(parseUnsignedList(unsignedListText(validators, 9, now + 400)));
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                required(deserializeManifest(top)),
                third,
                topSignature(third),
                kListVersion2,
                document,
                now);
        }),
        "The list to append to was signed under manifest sequence 5; append with a token "
        "whose manifest sequence is higher");
}

TEST_F(ListSigningTest, append_refuses_blobs_under_an_older_manifest)
{
    // A server verifies every blob under the newest manifest it has seen, so a
    // token appending to a document under an older manifest of the same key
    // file is refused, not signed again.
    auto const version2List = signed2();
    auto const rotated = publisher.rotated();
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            return makeSignedList(
                rotated.manifest, later, rotated.sign(later.bytes), kListVersion2, existing, now);
        });
    };

    EXPECT_EQ(appendError(version2List), kOlderManifest);

    // The top-level manifest is the token's; one entry carries the older one
    // as its own.
    json::Value document(json::ValueType::Object);
    document[jss::version] = static_cast<int>(kListVersion2);
    document[jss::public_key] = strHex(rotated.manifest.masterKey);
    document[jss::manifest] = rotated.token.manifest;
    document[jss::blobs_v2] = json::Value(json::ValueType::Array);
    auto first = version2List[jss::blobs_v2][0u];
    first[jss::manifest] = publisher.token.manifest;
    document[jss::blobs_v2].append(first);
    EXPECT_EQ(appendError(document), kOlderManifest);
}

TEST_F(ListSigningTest, append_reads_entry_manifests)
{
    auto const version2List = signed2();
    auto const rotated = publisher.rotated();
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const third = required(parseUnsignedList(unsignedListText(validators, 9, now + 400)));

    // A server emitted this document under the first manifest and added a blob
    // carrying the second: the first token is refused for the newer entry
    // manifest, the second for the blob under the older top-level one.
    {
        auto document = version2List;
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] = rotated.sign(later.bytes);
        entry[jss::manifest] = rotated.token.manifest;
        document[jss::blobs_v2].append(entry);
        EXPECT_EQ(
            errorOf([&] {
                return makeSignedList(
                    publisher.manifest,
                    third,
                    publisher.sign(third.bytes),
                    kListVersion2,
                    document,
                    now);
            }),
            "The list to append to was signed under manifest sequence 2; append with a token "
            "whose manifest sequence is higher");
        EXPECT_EQ(
            errorOf([&] {
                return makeSignedList(
                    rotated.manifest,
                    third,
                    rotated.sign(third.bytes),
                    kListVersion2,
                    document,
                    now);
            }),
            kOlderManifest);
    }

    // The token's manifest padded past the size a server reads is not taken
    // as the token's, at the top level or in an entry, whose manifest the
    // new document would copy.
    {
        std::string const padded = std::format(
            "{:!<{}}",
            publisher.token.manifest,
            publisher.token.manifest.size() + kManifestPadding);
        auto top = version2List;
        top[jss::manifest] = padded;
        auto entry = version2List;
        entry[jss::blobs_v2][0u][jss::manifest] = padded;
        for (auto const& document : {top, entry})
        {
            EXPECT_EQ(
                errorOf([&] {
                    return makeSignedList(
                        publisher.manifest,
                        later,
                        publisher.sign(later.bytes),
                        kListVersion2,
                        document,
                        now);
                }),
                "The list to append to holds an invalid manifest");
        }
    }
}

TEST_F(ListSigningTest, append_verifies_blob_signatures)
{
    // Two blobs signed under the first manifest, the second one's signature
    // swapped for the first's: every server refuses it today.
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const laterSignature = publisher.sign(later.bytes);
    auto document = required(
        makeSignedList(publisher.manifest, later, laterSignature, kListVersion2, signed2(), now));
    document[jss::blobs_v2][1u][jss::signature] = signature;

    auto const third = required(parseUnsignedList(unsignedListText(validators, 9, now + 400)));
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                publisher.manifest,
                third,
                publisher.sign(third.bytes),
                kListVersion2,
                document,
                now);
        }),
        "The list to append to holds a blob whose signature does not verify");

    // A rotated token is refused for the older manifest before any blob signature is checked.
    auto const rotated = publisher.rotated();
    EXPECT_EQ(
        errorOf([&] {
            return makeSignedList(
                rotated.manifest, third, rotated.sign(third.bytes), kListVersion2, document, now);
        }),
        kOlderManifest);
}

TEST_F(ListSigningTest, append_refuses_manifest_of_another_master_key)
{
    std::string const anotherMaster =
        "The list to append to holds a manifest for another master key";
    auto const rotated = publisher.rotated();
    auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
    auto const appendError = [&](json::Value const& existing) {
        return errorOf([&] {
            return makeSignedList(
                rotated.manifest, later, rotated.sign(later.bytes), kListVersion2, existing, now);
        });
    };

    // Another publisher's manifest at sequence 1, below the token's 2, so
    // the sequence check alone would take it for an older manifest of ours.
    Publisher const other;
    {
        auto document = signed2();
        document[jss::blobs_v2][0u][jss::manifest] = other.token.manifest;
        EXPECT_EQ(appendError(document), anotherMaster);
    }
    {
        auto document = signed2();
        document[jss::manifest] = other.token.manifest;
        EXPECT_EQ(appendError(document), anotherMaster);
    }

    // A revocation of the list's master key verifies but names no signing key.
    {
        SigningKeys revoking = publisher.keys;
        auto document = signed2();
        document[jss::blobs_v2][0u][jss::manifest] = required(revoking.revoke());
        EXPECT_EQ(appendError(document), "The list to append to holds an invalid manifest");
    }
}

TEST_F(ListSigningTest, verify_rejects_version_1_documents)
{
    auto const good = signed1();

    {
        auto tampered = good;
        auto text = list.bytes;
        constexpr std::string_view signedSequence = "\"sequence\":7";
        text.replace(text.find(signedSequence), signedSequence.size(), "\"sequence\":9");
        tampered[jss::blob] = base64Encode(text);
        expectError(tampered, "blob 0: the signature does not verify under the signing key");
    }
    {
        // A signed blob that lists a key twice.
        auto const text = unsignedListText({validators[0], validators[0]}, 7, now + 100);
        auto const key = required(deserializeManifest(base64Decode(validators[0].manifest)));
        auto twice = good;
        twice[jss::blob] = base64Encode(text);
        twice[jss::signature] = publisher.sign(text);
        expectError(
            twice,
            std::format("blob 0: \"validators\" lists {} more than once", strHex(key.masterKey)));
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
        auto const roster =
            required(parseUnsignedList(unsignedListText(makeValidators(2), 1, now + 100)));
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
        bad[jss::manifest] = required(revoked.revoke());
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
}

TEST_F(ListSigningTest, verify_rejects_version_2_documents)
{
    auto const good = signed1();
    auto const version2List = signed2();
    {
        auto bad = version2List;
        bad[jss::blobs_v2] = json::Value(json::ValueType::Array);
        expectError(bad, version2Shape);
        bad = version2List;
        bad[jss::blob] = "x";
        expectError(bad, version2Shape);
    }
    {
        auto bad = version2List;
        bad[jss::blobs_v2][0u].removeMember(jss::signature);
        expectError(bad, entryShape);
        bad = version2List;
        bad[jss::blobs_v2][0u][jss::manifest] = 5;
        expectError(bad, entryShape);
    }
    {
        Publisher const other;
        auto bad = version2List;
        bad[jss::blobs_v2][0u][jss::manifest] = other.token.manifest;
        expectError(bad, "blob 0: its \"manifest\" is not this publisher's");

        SigningKeys revoked = publisher.keys;
        bad[jss::blobs_v2][0u][jss::manifest] = required(revoked.revoke());
        expectError(bad, "blob 0: its \"manifest\" revokes the publisher's master key");
    }
    {
        // A later entry with a newer manifest: a server that holds that
        // manifest verifies every blob under it, so the first blob, signed
        // under the older one, is refused.
        auto const rotated = publisher.rotated();
        auto const later = required(parseUnsignedList(unsignedListText(validators, 8, now + 300)));
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] = rotated.sign(later.bytes);
        entry[jss::manifest] = rotated.token.manifest;
        auto newer = version2List;
        newer[jss::blobs_v2].append(entry);
        expectError(newer, kBelowNewest);
        expectError(newer, "blob 0: the signature does not verify under the signing key");
        EXPECT_EQ(
            verifyList(newer, std::nullopt, std::nullopt, now)["manifest_sequence"].asUInt(), 2u);

        // Placed first, it also leaves the blob signed under the older key refused.
        auto reordered = version2List;
        reordered[jss::blobs_v2] = json::Value(json::ValueType::Array);
        reordered[jss::blobs_v2].append(entry);
        reordered[jss::blobs_v2].append(version2List[jss::blobs_v2][0u]);
        expectError(reordered, "blob 1: the signature does not verify under the signing key");
    }
    {
        // The top-level manifest is one of the document's manifests, also
        // when every blob carries its own. Under the manifest its blob
        // carries, the document verifies.
        auto document = version2List;
        document[jss::blobs_v2][0u][jss::manifest] = publisher.token.manifest;
        expectOk(document);

        // Under the rotated manifest a server that holds it refuses the
        // blob, which applies the older one.
        auto const rotated = publisher.rotated();
        ASSERT_EQ(rotated.manifest.sequence, publisher.manifest.sequence + 1);
        document[jss::manifest] = rotated.token.manifest;
        expectError(document, kBelowNewest);
        auto const report = verifyList(document, std::nullopt, std::nullopt, now);
        EXPECT_EQ(report["manifest_sequence"].asUInt(), 2u);
        EXPECT_EQ(report["signing_key"].asString(), strHex(rotated.signingKey));

        // The blob signed with the rotated key still carries the older manifest.
        document[jss::blobs_v2][0u][jss::signature] = rotated.sign(list.bytes);
        expectError(document, kBelowNewest);
    }
    {
        // A manifest longer than a server reads is refused, at the top level and in an entry.
        std::string const padded = std::format(
            "{:!<{}}",
            publisher.token.manifest,
            publisher.token.manifest.size() + kManifestPadding);
        auto bad = good;
        bad[jss::manifest] = padded;
        expectError(bad, "\"manifest\" does not deserialize and verify");

        auto entry = version2List;
        entry[jss::blobs_v2][0u][jss::manifest] = padded;
        expectError(entry, "blob 0: its \"manifest\" is not this publisher's");
    }
    {
        // The blob is parsed as a server parses it: trailing text after the object is
        // ignored, a comment between a name and its colon is not.
        auto trailing = list;
        trailing.bytes += " x";
        auto ok = good;
        ok[jss::blob] = base64Encode(trailing.bytes);
        ok[jss::signature] = publisher.sign(trailing.bytes);
        expectOk(ok);

        auto commented = list;
        auto const colon = commented.bytes.find(':');
        ASSERT_NE(colon, std::string::npos);
        commented.bytes.insert(colon, "/* c */");
        auto bad = good;
        bad[jss::blob] = base64Encode(commented.bytes);
        bad[jss::signature] = publisher.sign(commented.bytes);
        expectError(bad, "blob 0: Not a JSON object");
    }
}

// One case per operand of each shape check.
TEST_F(ListSigningTest, verify_rejects_each_malformed_shape)
{
    auto const good = signed1();
    auto const version2List = signed2();
    std::string const versionError = "\"version\" must be 1 or 2";
    std::string const stringsError = R"("public_key" and "manifest" must be strings)";
    std::string const version1Shape =
        R"(a version 1 list needs "blob" and "signature" and no "blobs_v2")";
    // One change to a good document in each case.
    std::vector<DocumentCase> const cases{
        {
            .name = "no version",
            .base = &good,
            .mutate = [](json::Value& document) { document.removeMember(jss::version); },
            .expected = versionError,
        },
        {
            .name = "version as a string",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::version] = "1"; },
            .expected = versionError,
        },
        {
            .name = "no public_key",
            .base = &good,
            .mutate = [](json::Value& document) { document.removeMember(jss::public_key); },
            .expected = stringsError,
        },
        {
            .name = "no manifest",
            .base = &good,
            .mutate = [](json::Value& document) { document.removeMember(jss::manifest); },
            .expected = stringsError,
        },
        {
            .name = "manifest that is not a string",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::manifest] = 5; },
            .expected = stringsError,
        },
        {
            .name = "public_key that is not a key",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::public_key] = "zz"; },
            .expected = "\"public_key\" is not the manifest's master key",
        },
        {
            .name = "no blob",
            .base = &good,
            .mutate = [](json::Value& document) { document.removeMember(jss::blob); },
            .expected = version1Shape,
        },
        {
            .name = "blob that is not a string",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::blob] = 5; },
            .expected = version1Shape,
        },
        {
            .name = "no signature",
            .base = &good,
            .mutate = [](json::Value& document) { document.removeMember(jss::signature); },
            .expected = version1Shape,
        },
        {
            .name = "signature that is not a string",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::signature] = 5; },
            .expected = version1Shape,
        },
        {
            .name = "no blobs_v2",
            .base = &version2List,
            .mutate = [](json::Value& document) { document.removeMember(jss::blobs_v2); },
            .expected = version2Shape,
        },
        {
            .name = "blobs_v2 that is not an array",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2] = 5; },
            .expected = version2Shape,
        },
        {
            .name = "one blob more than a document holds",
            .base = &version2List,
            .mutate =
                [&](json::Value& document) {
                    while (document[jss::blobs_v2].size() < kMaxBlobs + 1)
                        document[jss::blobs_v2].append(version2List[jss::blobs_v2][0u]);
                },
            .expected = version2Shape,
        },
        {
            .name = "top-level signature in a version 2 list",
            .base = &version2List,
            .mutate = [&](json::Value& document) { document[jss::signature] = signature; },
            .expected = version2Shape,
        },
        {
            .name = "entry that is not an object",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2][0u] = 5; },
            .expected = entryShape,
        },
        {
            .name = "entry without a blob",
            .base = &version2List,
            .mutate =
                [](json::Value& document) { document[jss::blobs_v2][0u].removeMember(jss::blob); },
            .expected = entryShape,
        },
        {
            .name = "entry blob that is not a string",
            .base = &version2List,
            .mutate = [](json::Value& document) { document[jss::blobs_v2][0u][jss::blob] = 5; },
            .expected = entryShape,
        },
        {
            .name = "entry signature that is not a string",
            .base = &version2List,
            .mutate =
                [](json::Value& document) { document[jss::blobs_v2][0u][jss::signature] = 5; },
            .expected = entryShape,
        },
        {
            .name = "entry manifest that is not a manifest",
            .base = &version2List,
            .mutate =
                [](json::Value& document) { document[jss::blobs_v2][0u][jss::manifest] = "AAAA"; },
            .expected = "blob 0: its \"manifest\" is not this publisher's",
        },
        {
            .name = "signature that is not hex",
            .base = &good,
            .mutate = [](json::Value& document) { document[jss::signature] = "zz"; },
            .expected = "blob 0: the signature does not verify under the signing key",
        },
    };
    for (auto const& [name, base, mutate, expected] : cases)
    {
        SCOPED_TRACE(name);
        auto document = *base;
        mutate(document);
        expectError(document, expected);
    }
    {
        // A manifest whose master signature was made with another secret deserializes but
        // does not verify.
        auto const signing = randomKeyPair(KeyType::Ed25519);
        auto const forged = makeManifest(
            publisher.manifest.masterKey,
            randomSecretKey(),
            signing.first,
            signing.second,
            publisher.manifest.sequence);
        ASSERT_TRUE(deserializeManifest(forged));
        auto bad = good;
        bad[jss::manifest] = base64Encode(forged);
        expectError(bad, "\"manifest\" does not deserialize and verify");
    }
}

TEST_F(ListSigningTest, verify_reports_order)
{
    auto const version2List = signed2();
    auto const later =
        required(parseUnsignedList(unsignedListText(validators, 8, now + 300, now + 50)));
    auto const laterSignature = publisher.sign(later.bytes);

    // A blob whose "effective" is after now still verifies, and the report
    // carries its effective time.
    {
        auto const pending = required(makeSignedList(
            publisher.manifest, later, laterSignature, kListVersion2, version2List, now));
        ASSERT_EQ(pending[jss::blobs_v2].size(), 2u);
        auto const report = verifyList(pending, std::nullopt, std::nullopt, now);
        EXPECT_TRUE(report["ok"].asBool()) << to_string(report);
        EXPECT_EQ(report["blobs"][1u][jss::effective].asUInt(), now + 50);
    }

    // Blob sequences 8 then 7 are out of order.
    {
        json::Value entry(json::ValueType::Object);
        entry[jss::blob] = base64Encode(later.bytes);
        entry[jss::signature] = laterSignature;
        auto reversed = version2List;
        reversed[jss::blobs_v2] = json::Value(json::ValueType::Array);
        reversed[jss::blobs_v2].append(entry);
        reversed[jss::blobs_v2].append(version2List[jss::blobs_v2][0u]);
        expectError(reversed, "blob 1: \"sequence\" is not above blob 0's");

        // The same sequence twice is not above either.
        auto repeated = version2List;
        repeated[jss::blobs_v2].append(version2List[jss::blobs_v2][0u]);
        expectError(repeated, "blob 1: \"sequence\" is not above blob 0's");
    }
}

TEST_F(ListSigningTest, boundaries)
{
    // A blob is expired at its expiration time.
    {
        auto const report = verifyList(signed1(), std::nullopt, std::nullopt, list.expiration);
        EXPECT_FALSE(report["ok"].asBool()) << to_string(report);
        EXPECT_TRUE(report["blobs"][0u]["expired"].asBool()) << to_string(report);
        expectError(signed1(), "blob 0: expired", std::nullopt, std::nullopt, list.expiration);
    }

    // A version 2 document of exactly the most blobs verifies.
    {
        auto document = signed2();
        for (std::uint32_t sequence = list.sequence + 1; sequence < list.sequence + kMaxBlobs;
             ++sequence)
        {
            auto const next =
                required(parseUnsignedList(unsignedListText(validators, sequence, now + 300)));
            document = required(makeSignedList(
                publisher.manifest,
                next,
                publisher.sign(next.bytes),
                kListVersion2,
                document,
                now));
        }
        ASSERT_EQ(document[jss::blobs_v2].size(), kMaxBlobs);
        expectOk(document);
    }

    // "effective" may be 0 and not below it.
    ASSERT_EQ(errorOfParse(unsignedListText(validators, 5, 1000, 0)), "");
    EXPECT_EQ(required(parseUnsignedList(unsignedListText(validators, 5, 1000, 0))).effective, 0u);
    EXPECT_EQ(
        errorOfParse(
            "{\"sequence\": 1, \"effective\": -1, \"expiration\": 1000, \"validators\": []}"),
        "\"effective\" must be an integer from 0 to 2147483647");

    // Version 2 without a document to append to holds exactly the new blob.
    {
        auto const version2List = signed2();
        ASSERT_TRUE(version2List[jss::blobs_v2].isArray());
        ASSERT_EQ(version2List[jss::blobs_v2].size(), 1u);
        EXPECT_EQ(version2List[jss::blobs_v2][0u][jss::blob].asString(), base64Encode(list.bytes));
        EXPECT_EQ(version2List[jss::blobs_v2][0u][jss::signature].asString(), signature);
        EXPECT_FALSE(version2List[jss::blobs_v2][0u].isMember(jss::manifest));
    }
}

}  // namespace xrpl::tools::test
