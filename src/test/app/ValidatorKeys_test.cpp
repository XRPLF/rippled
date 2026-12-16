#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/TrustedPublisherServer.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/WSClient.h>
#include <test/jtx/envconfig.h>
#include <test/unit_test/utils.h>

#include <xrpld/app/misc/ValidatorKeys.h>
#include <xrpld/core/Config.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/json_value.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/HashPrefix.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/Sign.h>
#include <xrpl/protocol/UintTypes.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::test {

class ValidatorKeys_test : public beast::unit_test::Suite
{
    // Used with [validation_seed]
    std::string const seed_ = "shUwVw52ofnCUX5m7kPTKzJdr4HEH";

    // Used with [validation_token]
    std::string const tokenSecretStr_ = "paQmjZ37pKKPMrgadBLsuf9ab7Y7EUNzh27LQrZqoexpAs31nJi";

    std::vector<std::string> const tokenBlob_ = {
        "    eyJ2YWxpZGF0aW9uX3NlY3JldF9rZXkiOiI5ZWQ0NWY4NjYyNDFjYzE4YTI3NDdiNT\n",
        " \tQzODdjMDYyNTkwNzk3MmY0ZTcxOTAyMzFmYWE5Mzc0NTdmYTlkYWY2IiwibWFuaWZl     \n",
        "\tc3QiOiJKQUFBQUFGeEllMUZ0d21pbXZHdEgyaUNjTUpxQzlnVkZLaWxHZncxL3ZDeE\n",
        "\t hYWExwbGMyR25NaEFrRTFhZ3FYeEJ3RHdEYklENk9NU1l1TTBGREFscEFnTms4U0tG\t  \t\n",
        "bjdNTzJmZGtjd1JRSWhBT25ndTlzQUtxWFlvdUorbDJWMFcrc0FPa1ZCK1pSUzZQU2\n",
        "hsSkFmVXNYZkFpQnNWSkdlc2FhZE9KYy9hQVpva1MxdnltR21WcmxIUEtXWDNZeXd1\n",
        "NmluOEhBU1FLUHVnQkQ2N2tNYVJGR3ZtcEFUSGxHS0pkdkRGbFdQWXk1QXFEZWRGdj\n",
        "VUSmEydzBpMjFlcTNNWXl3TFZKWm5GT3I3QzBrdzJBaVR6U0NqSXpkaXRROD0ifQ==\n",
    };

    std::string const tokenManifest_ =
        "JAAAAAFxIe1FtwmimvGtH2iCcMJqC9gVFKilGfw1/vCxHXXLplc2GnMhAkE1agqXxBwD"
        "wDbID6OMSYuM0FDAlpAgNk8SKFn7MO2fdkcwRQIhAOngu9sAKqXYouJ+l2V0W+sAOkVB"
        "+ZRS6PShlJAfUsXfAiBsVJGesaadOJc/aAZokS1vymGmVrlHPKWX3Yywu6in8HASQKPu"
        "gBD67kMaRFGvmpATHlGKJdvDFlWPYy5AqDedFv5TJa2w0i21eq3MYywLVJZnFOr7C0kw"
        "2AiTzSCjIzditQ8=";

    // Manifest does not match private key
    std::vector<std::string> const invalidTokenBlob_ = {
        "eyJtYW5pZmVzdCI6IkpBQUFBQVZ4SWUyOVVBdzViZFJudHJ1elVkREk4aDNGV1JWZl\n",
        "k3SXVIaUlKQUhJd3MxdzZzM01oQWtsa1VXQWR2RnFRVGRlSEpvS1pNY0hlS0RzOExo\n",
        "b3d3bDlHOEdkVGNJbmFka1l3UkFJZ0h2Q01lQU1aSzlqQnV2aFhlaFRLRzVDQ3BBR1\n",
        "k0bGtvZHRXYW84UGhzR3NDSUREVTA1d1c3bWNiMjlVNkMvTHBpZmgvakZPRGhFR21i\n",
        "NWF6dTJMVHlqL1pjQkpBbitmNGhtQTQ0U0tYbGtTTUFqak1rSWRyR1Rxa21SNjBzVG\n",
        "JaTjZOOUYwdk9UV3VYcUZ6eDFoSGIyL0RqWElVZXhDVGlITEcxTG9UdUp1eXdXbk55\n",
        "RFE9PSIsInZhbGlkYXRpb25fc2VjcmV0X2tleSI6IjkyRDhCNDBGMzYwMTc5MTkwMU\n",
        "MzQTUzMzI3NzBDMkUwMTA4MDI0NTZFOEM2QkI0NEQ0N0FFREQ0NzJGMDQ2RkYifQ==\n",
    };

public:
    void
    run() override
    {
        // We're only using Env for its Journal.  That Journal gives better
        // coverage in unit tests.
        test::jtx::Env env{*this, test::jtx::envconfig(), nullptr, beast::Severity::Disabled};
        beast::Journal const journal{env.app().getJournal("ValidatorKeys_test")};

        // Keys/ID when using [validation_seed]
        SecretKey const seedSecretKey =
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            generateSecretKey(KeyType::Secp256k1, *parseBase58<Seed>(seed_));
        PublicKey const seedPublicKey = derivePublicKey(KeyType::Secp256k1, seedSecretKey);
        BEAST_EXPECTS(
            strHex(seedPublicKey) ==
                "03BDC3262910FCB7E96FAF3B51C3DCD42684F9C23A0BA906FD8EEA682ECE701A2B",
            strHex(seedPublicKey));
        NodeID const seedNodeID = calcNodeID(seedPublicKey);

        // Keys when using [validation_token]
        auto const tokenSecretKey =
            // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
            *parseBase58<SecretKey>(TokenType::NodePrivate, tokenSecretStr_);

        auto const tokenPublicKey = derivePublicKey(KeyType::Secp256k1, tokenSecretKey);
        BEAST_EXPECTS(
            strHex(tokenPublicKey) ==
                "0241356A0A97C41C03C036C80FA38C498B8CD050C0969020364F122859FB30ED9F",
            strHex(tokenPublicKey));

        auto const m = deserializeManifest(base64Decode(tokenManifest_));
        BEAST_EXPECT(m);

        // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
        NodeID const tokenNodeID = calcNodeID(m->masterKey);

        {
            // No config -> no key but valid
            Config const c;
            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
            BEAST_EXPECT(!k.configInvalid());
        }
        {
            // validation seed section -> empty manifest and valid seeds
            Config c;
            c.section(Sections::kValidationSeed).append(seed_);

            ValidatorKeys k{c, journal};
            if (BEAST_EXPECT(k.keys); k.keys.has_value())
            {
                BEAST_EXPECT(k.keys->publicKey == seedPublicKey);
                BEAST_EXPECT(test::equal(k.keys->secretKey, seedSecretKey));
            }
            BEAST_EXPECT(k.nodeID == seedNodeID);
            BEAST_EXPECT(k.manifest.empty());
            BEAST_EXPECT(!k.configInvalid());
        }

        {
            // validation seed bad seed -> invalid
            Config c;
            c.section(Sections::kValidationSeed).append("badseed");

            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // validator token
            Config c;
            c.section(Sections::kValidatorToken).append(tokenBlob_);
            ValidatorKeys k{c, journal};

            if (BEAST_EXPECT(k.keys); k.keys.has_value())
            {
                BEAST_EXPECT(k.keys->publicKey == tokenPublicKey);
                BEAST_EXPECT(test::equal(k.keys->secretKey, tokenSecretKey));
            }
            BEAST_EXPECT(k.nodeID == tokenNodeID);
            BEAST_EXPECT(k.manifest == tokenManifest_);
            BEAST_EXPECT(!k.configInvalid());
        }
        {
            // invalid validator token
            Config c;
            c.section(Sections::kValidatorToken).append("badtoken");
            ValidatorKeys const k{c, journal};
            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // Cannot specify both
            Config c;
            c.section(Sections::kValidationSeed).append(seed_);
            c.section(Sections::kValidatorToken).append(tokenBlob_);
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // Token manifest and private key must match
            Config c;
            c.section(Sections::kValidatorToken).append(invalidTokenBlob_);
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        // A [validator_token] made of a manifest and a validation secret.
        auto const makeToken = [](std::string const& manifest, SecretKey const& secret) {
            return base64Encode(
                R"({"manifest":")" + manifest + R"(","validation_secret_key":")" +
                strHex(Slice{secret.data(), secret.size()}) + R"("})");
        };
        auto const master = generateKeyPair(KeyType::Ed25519, generateSeed("master"));

        {
            // The signing key of the token's manifest must be secp256k1
            auto const signing = generateKeyPair(KeyType::Ed25519, generateSeed("signing"));
            Config c;
            c.section(Sections::kValidatorToken)
                .append(makeToken(
                    TrustedPublisherServer::makeManifestString(
                        master.first, master.second, signing.first, signing.second, 1),
                    signing.second));
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        {
            // A revocation manifest has no signing key
            STObject st(sfGeneric);
            st[sfSequence] = std::numeric_limits<std::uint32_t>::max();
            st[sfPublicKey] = master.first;
            sign(st, HashPrefix::Manifest, KeyType::Ed25519, master.second, sfMasterSignature);
            Serializer s;
            st.add(s);

            Config c;
            c.section(Sections::kValidatorToken)
                .append(makeToken(
                    base64Encode(std::string(static_cast<char const*>(s.data()), s.size())),
                    randomSecretKey()));
            ValidatorKeys const k{c, journal};

            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
            BEAST_EXPECT(k.manifest.empty());
        }

        testUovEphemeralKeyType(journal);
        testUovKeyWaitsForQuantumUOV();
    }

private:
    void
    testUovEphemeralKeyType(beast::Journal const& journal)
    {
        testcase("validator_ephemeral_key_type");

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = test::jtx::randomUOVValidatorKey();

        auto const tokenOf = [](std::string const& manifest, SecretKey const& secret) {
            json::Value token;
            token["manifest"] = base64Encode(manifest);
            token["validation_secret_key"] = strHex(secret);
            return base64Encode(to_string(token));
        };
        auto const load = [&journal](
                              std::string const& section,
                              std::string const& token,
                              std::optional<std::string> const& ephemeralType) {
            Config c;
            c.section(section).append(token);
            if (ephemeralType)
                c.section(Sections::kValidatorEphemeralKeyType).append(*ephemeralType);
            return ValidatorKeys{c, journal};
        };

        auto const token =
            tokenOf(test::jtx::uovValidatorManifest(master, signing, 1), signing.seed);

        // A secp256k1 master with a uov ephemeral key: the node signs with the reference.
        {
            auto const k = load(Sections::kValidatorToken, token, "uov");
            BEAST_EXPECT(!k.configInvalid());
            BEAST_EXPECT(k.keys && k.keys->publicKey == signing.reference);
            BEAST_EXPECT(k.keys && k.keys->masterPublicKey == master.first);
            BEAST_EXPECT(k.nodeID == calcNodeID(master.first));
            BEAST_EXPECT(k.sequence == 1);

            // The secret is expanded once, when the keys load, and signs
            // with the key of the reference.
            BEAST_EXPECT(k.keys && k.keys->uovSecretKey);
            if (k.keys && k.keys->uovSecretKey)
            {
                UInt256 const digest{7};
                auto const sig = k.keys->signDigest(digest);
                BEAST_EXPECT(
                    pq::verify(
                        makeSlice(signing.keyForm),
                        Slice(digest.data(), digest.size()),
                        Slice(sig.data(), sig.size())));
            }
        }

        auto const refused = [&](ValidatorKeys const& k) {
            BEAST_EXPECT(k.configInvalid());
            BEAST_EXPECT(!k.keys);
        };

        // Without the setting, the seed's secp256k1 key is not the manifest's signing key.
        refused(load(Sections::kValidatorToken, token, std::nullopt));
        // Another value.
        refused(load(Sections::kValidatorToken, token, "secp256k1"));
        // A seed alone has no manifest to carry the uov key.
        refused(load(Sections::kValidationSeed, seed_, "uov"));
        // A uov master key signs only for a uov signing key: its token with a secp256k1
        // signing key is refused at start.
        {
            auto const uovMaster = test::jtx::randomUOVValidatorKey();
            auto const secp = randomKeyPair(KeyType::Secp256k1);
            refused(load(
                Sections::kValidatorToken,
                tokenOf(test::jtx::uovMasterManifest(uovMaster, secp, 1), secp.second),
                std::nullopt));
        }
        // A seed that is not the manifest's signing key.
        refused(load(
            Sections::kValidatorToken,
            tokenOf(
                test::jtx::uovValidatorManifest(master, signing, 1),
                test::jtx::randomUOVValidatorKey().seed),
            "uov"));
    }

    void
    testUovKeyWaitsForQuantumUOV()
    {
        testcase("A uov validator key signs only once QuantumUOV is enabled");
        using namespace test::jtx;
        using namespace std::chrono_literals;

        auto const master = randomKeyPair(KeyType::Secp256k1);
        auto const signing = test::jtx::randomUOVValidatorKey();
        json::Value token;
        token["manifest"] = base64Encode(test::jtx::uovValidatorManifest(master, signing, 1));
        token["validation_secret_key"] = strHex(signing.seed);
        auto const tokenText = base64Encode(to_string(token));
        std::string const reference = strHex(signing.reference);
        std::string const waiting = "waits for QuantumUOV";

        for (bool const uovEnabled : {false, true})
        {
            std::string logs;
            {
                Env env{
                    *this,
                    envconfig([&tokenText](std::unique_ptr<Config> cfg) {
                        cfg->section(Sections::kValidatorToken).append(tokenText);
                        cfg->section(Sections::kValidatorEphemeralKeyType).append("uov");
                        return cfg;
                    }),
                    uovEnabled ? testableAmendments() : testableAmendments() - featureQuantumUOV,
                    std::make_unique<CaptureLogs>(&logs),
                    beast::Severity::Warning};

                auto wsc = makeWSClient(env.app().config());
                json::Value stream;
                stream[jss::streams] = json::ValueType::Array;
                stream[jss::streams].append("validations");
                BEAST_EXPECT(wsc->invoke("subscribe", stream)[jss::status] == "success");

                // A validation signed by the uov key is sent only with QuantumUOV.
                for (int i = 0; i < 3; ++i)
                {
                    env.close();
                    BEAST_EXPECT(
                        wsc->findMsg(
                               1s,
                               [&reference](json::Value const& jv) {
                                   return jv[jss::type] == "validationReceived" &&
                                       jv[jss::validation_public_key] == reference;
                               })
                            .has_value() == uovEnabled);
                }
            }

            // The server says once that its key waits. With QuantumUOV it can say so for the
            // first round, whose ledger comes before the one that enables the amendments.
            std::size_t count = 0;
            for (auto at = logs.find(waiting); at != std::string::npos;
                 at = logs.find(waiting, at + 1))
                ++count;
            BEAST_EXPECTS(uovEnabled ? count <= 1 : count == 1, logs);
        }
    }
};  // namespace test

BEAST_DEFINE_TESTSUITE(ValidatorKeys, app, xrpl);

}  // namespace xrpl::test
