#include <test/jtx/Env.h>

#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/base64.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/random.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/tokens.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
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
    testFalconGate()
    {
        testcase("Falcon node key needs featureQuantumFalcon");

        using namespace jtx;
        for (bool const falcon : {false, true})
        {
            auto const all = testableAmendments();
            Env env(*this, falcon ? all : all - featureQuantumFalcon);

            uint256 sharedValue;
            for (std::size_t i = 0; i < sharedValue.size(); ++i)
                sharedValue.data()[i] = static_cast<std::uint8_t>(randInt<unsigned>(0, 255));

            boost::beast::http::fields headers;
            auto const localIP = boost::asio::ip::make_address("127.0.0.1");
            auto const remoteIP = boost::asio::ip::make_address("192.168.1.100");
            buildHandshake(headers, sharedValue, std::nullopt, localIP, remoteIP, env.app());

            // the peer presents a Falcon node key and its session signature
            auto const keys = randomKeyPair(KeyType::Falcon);
            auto const sig = signDigest(keys.first, keys.second, sharedValue);
            headers.set("Public-Key", toBase58(TokenType::NodePublic, keys.first));
            headers.set("Session-Signature", base64Encode(sig.data(), sig.size()));

            std::optional<PublicKey> accepted;
            std::string error;
            try
            {
                accepted = verifyHandshake(
                    headers, sharedValue, std::nullopt, localIP, remoteIP, env.app());
            }
            catch (std::runtime_error const& e)
            {
                error = e.what();
            }
            if (falcon)
            {
                BEAST_EXPECTS(accepted == keys.first, error);
            }
            else
            {
                BEAST_EXPECTS(error == "Unsupported public key type", error);
            }
        }
    }

    void
    run() override
    {
        testHandshake();
        testFalconGate();
    }
};

BEAST_DEFINE_TESTSUITE(handshake, overlay, xrpl);

}  // namespace xrpl::test
