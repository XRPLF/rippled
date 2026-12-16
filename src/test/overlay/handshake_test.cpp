#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>

#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/config/Constants.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Seed.h>
#include <xrpl/protocol/tokens.h>

#include <boost/beast/http/fields.hpp>

#include <exception>
#include <memory>
#include <optional>
#include <string>

namespace xrpl::test {

class handshake_test : public beast::unit_test::Suite
{
public:
    handshake_test() = default;

    void
    testHandshake()
    {
        testcase("X-Protocol-Ctl");
        boost::beast::http::fields headers;
        headers.insert(
            "X-Protocol-Ctl",
            "feature1=v1,v2,v3; feature2=v4; feature3=10; feature4=1; "
            "feature5=v6");
        BEAST_EXPECT(!featureEnabled(headers, "feature1"));
        BEAST_EXPECT(!isFeatureValue(headers, "feature1", "2"));
        BEAST_EXPECT(isFeatureValue(headers, "feature1", "v1"));
        BEAST_EXPECT(isFeatureValue(headers, "feature1", "v2"));
        BEAST_EXPECT(isFeatureValue(headers, "feature1", "v3"));
        BEAST_EXPECT(isFeatureValue(headers, "feature2", "v4"));
        BEAST_EXPECT(!isFeatureValue(headers, "feature3", "1"));
        BEAST_EXPECT(isFeatureValue(headers, "feature3", "10"));
        BEAST_EXPECT(!isFeatureValue(headers, "feature4", "10"));
        BEAST_EXPECT(isFeatureValue(headers, "feature4", "1"));
        BEAST_EXPECT(!featureEnabled(headers, "v6"));
    }

    void
    testNodeIdentity()
    {
        testcase("Node identity");
        using namespace jtx;

        auto const withNodeSeed = [](char const* passphrase) {
            return envconfig([passphrase](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kNodeSeed).append(toBase58(generateSeed(passphrase)));
                return cfg;
            });
        };
        Env a{*this, withNodeSeed("node a")};
        Env b{*this, withNodeSeed("node b")};

        UInt256 sharedValue;
        if (!BEAST_EXPECT(sharedValue.parseHex(
                "4BC50C1B9E3F6A2D7C8E5F1A0B9D8C7E6F5A4B3C2D1E0F9A8B7C6D5E4F3A2B1C")))
            return;

        // RFC 6979 makes the session signature a function of the node key and
        // the shared value alone, so both header values are fixed.
        boost::beast::http::fields headers;
        buildHandshake(headers, sharedValue, std::nullopt, {}, {}, a.app());
        BEAST_EXPECTS(
            headers["Public-Key"] == "n9LwjqJKRwKTrwEmLbjdnsY8WkSK8z877TLWyFR16TNttPRokQab",
            std::string(headers["Public-Key"]));
        BEAST_EXPECTS(
            headers["Session-Signature"] ==
                "MEQCIGDuu4pYgttSjCnQ0JSlJS6QKyJXuMXYBLGR9KTsE4/QAiBQfY/"
                "ExjxyxLXKGDYE6plWHKN6+ukbqyO9virvGu9+cQ==",
            std::string(headers["Session-Signature"]));

        try
        {
            auto const key = verifyHandshake(headers, sharedValue, std::nullopt, {}, {}, b.app());
            BEAST_EXPECT(key == a.app().nodeIdentity().first);
        }
        catch (std::exception const& e)
        {
            fail(std::string("Unexpected exception thrown: ") + e.what());
        }

        // A node identity is a secp256k1 key.
        headers.set(
            "Public-Key",
            toBase58(
                TokenType::NodePublic,
                generateKeyPair(KeyType::Ed25519, generateSeed("node a")).first));
        try
        {
            verifyHandshake(headers, sharedValue, std::nullopt, {}, {}, b.app());
            fail("An Ed25519 node identity was accepted");
        }
        catch (std::exception const& e)
        {
            BEAST_EXPECTS(std::string(e.what()) == "Unsupported public key type", e.what());
        }
    }

    void
    run() override
    {
        testHandshake();
        testNodeIdentity();
    }
};

BEAST_DEFINE_TESTSUITE(handshake, overlay, xrpl);

}  // namespace xrpl::test
