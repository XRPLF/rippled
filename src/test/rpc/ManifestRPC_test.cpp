// Copyright (c) 2020 Dev Null Productions

#include <test/jtx/Env.h>
#include <test/jtx/UOVValidatorKey.h>
#include <test/jtx/envconfig.h>

#include <xrpld/core/Config.h>

#include <xrpl/basics/strHex.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/json/to_string.h>
#include <xrpl/protocol/ErrorCodes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/jss.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/server/Manifest.h>

#include <memory>
#include <string>
#include <utility>

namespace xrpl::test {

class ManifestRPC_test : public beast::unit_test::Suite
{
public:
    void
    testErrors()
    {
        testcase("Errors");

        using namespace jtx;
        Env env(*this);
        {
            // manifest with no public key
            auto const info = env.rpc("json", "manifest", "{ }");
            BEAST_EXPECT(info[jss::result][jss::error] == "invalidParams");
            BEAST_EXPECT(info[jss::result][jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(info[jss::result][jss::error_message] == "Missing field 'public_key'.");
        }
        {
            // manifest with malformed public key
            auto const info = env.rpc(
                "json",
                "manifest",
                "{ \"public_key\": "
                "\"abcdef12345\"}");
            BEAST_EXPECT(info[jss::result][jss::error] == "invalidParams");
            BEAST_EXPECT(info[jss::result][jss::error_code] == RpcInvalidParams);
            BEAST_EXPECT(info[jss::result][jss::error_message] == "Invalid parameters.");
        }
    }

    void
    testLookup()
    {
        testcase("Lookup");

        using namespace jtx;
        std::string const key = "n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7";
        Env env{*this, envconfig([&key](std::unique_ptr<Config> cfg) {
                    cfg->section(Sections::kValidators).append(key);
                    return cfg;
                })};
        {
            auto const info = env.rpc(
                "json",
                "manifest",
                "{ \"public_key\": "
                "\"" +
                    key + "\"}");
            BEAST_EXPECT(info[jss::result][jss::requested] == key);
            BEAST_EXPECT(info[jss::result][jss::status] == "success");
        }
    }

    void
    testManifestUnknownKey()
    {
        testcase("Manifest of an unknown key");

        using namespace jtx;
        // No manifest names this key. The cache answers a key that it does
        // not hold with the key itself, so the reply gives the key as its own
        // master and ephemeral key, and no manifest, sequence or domain.
        std::string const key = "n949f75evCHwgyP4fPVgaHqNHxUVN15PsJEZ3B3HnXPcPjcZAoy7";
        Env env{*this};
        auto const result =
            env.rpc("json", "manifest", R"({ "public_key": ")" + key + R"("})")[jss::result];
        BEAST_EXPECTS(result[jss::status] == "success", to_string(result));
        BEAST_EXPECTS(result[jss::requested] == key, to_string(result));
        BEAST_EXPECTS(!result.isMember(jss::manifest), to_string(result));
        if (!BEAST_EXPECTS(result.isMember(jss::details), to_string(result)))
            return;
        auto const& details = result[jss::details];
        BEAST_EXPECTS(details[jss::master_key] == key, to_string(result));
        BEAST_EXPECTS(details[jss::ephemeral_key] == key, to_string(result));
        BEAST_EXPECTS(!details.isMember(jss::seq), to_string(result));
        BEAST_EXPECTS(!details.isMember(jss::domain), to_string(result));
    }

    void
    testUovEphemeralKey()
    {
        testcase("uov ephemeral key");

        using namespace jtx;
        // A secp256k1 or ed25519 master key is named in Base58, and its uov
        // ephemeral key by the 66 hex characters of its reference.
        for (auto const keyType : {KeyType::Secp256k1, KeyType::Ed25519})
        {
            Env env{*this};
            auto const master = randomKeyPair(keyType);
            auto const& signing = uovKey(0);
            auto m = deserializeManifest(uovValidatorManifest(master, signing, 1));
            BEAST_EXPECT(m);
            if (!m)
                return;
            auto const disposition = env.app().getValidatorManifests().applyManifest(
                std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
            BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

            auto const masterKey = toBase58(TokenType::NodePublic, master.first);
            auto const info =
                env.rpc("json", "manifest", R"({ "public_key": ")" + masterKey + R"("})");
            auto const& details = info[jss::result][jss::details];
            BEAST_EXPECTS(details[jss::master_key] == masterKey, to_string(info));
            BEAST_EXPECTS(
                details[jss::ephemeral_key] == strHex(signing.reference),
                to_string(details[jss::ephemeral_key]));
            BEAST_EXPECTS(
                details[jss::ephemeral_key].asString().size() == 66,
                std::to_string(details[jss::ephemeral_key].asString().size()));
        }
    }

    void
    testUovMasterKey()
    {
        testcase("uov master key");

        using namespace jtx;
        Env env{*this};
        auto const& master = uovKey(0);
        auto const& signing = uovKey(1);
        auto m = deserializeManifest(uovMasterManifest(master, signing, 1));
        BEAST_EXPECT(m);
        if (!m)
            return;
        auto const disposition = env.app().getValidatorManifests().applyManifest(
            std::move(*m), ManifestRateLimitCapPolicy::Uncapped);
        BEAST_EXPECTS(disposition == ManifestDisposition::Accepted, to_string(disposition));

        // The master key is named by the 66 hex characters of its reference, in and out, and
        // so is the ephemeral key.
        auto const masterKey = strHex(master.reference);
        BEAST_EXPECT(masterKey.size() == 66 && masterKey.starts_with("F2"));
        for (auto const& requested : {masterKey, strHex(signing.reference)})
        {
            auto const info =
                env.rpc("json", "manifest", R"({ "public_key": ")" + requested + R"("})");
            auto const& details = info[jss::result][jss::details];
            BEAST_EXPECTS(details[jss::master_key] == masterKey, to_string(info));
            BEAST_EXPECTS(
                details[jss::ephemeral_key] == strHex(signing.reference),
                to_string(details[jss::ephemeral_key]));
        }

        // The Base58 form of a reference is not a key.
        auto const info = env.rpc(
            "json",
            "manifest",
            R"({ "public_key": ")" +
                encodeBase58Token(
                    TokenType::NodePublic, master.reference.data(), master.reference.size()) +
                R"("})");
        BEAST_EXPECTS(
            info[jss::result][jss::error] == "invalidParams",
            to_string(info[jss::result][jss::error]));
    }

    void
    run() override
    {
        testErrors();
        testLookup();
        testManifestUnknownKey();
        testUovEphemeralKey();
        testUovMasterKey();
    }
};

BEAST_DEFINE_TESTSUITE(ManifestRPC, rpc, xrpl);
}  // namespace xrpl::test
