#include <test/jtx/Env.h>
#include <test/jtx/RawTransport.h>
#include <test/jtx/RpcRequests.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/json/to_string.h>

#include <boost/beast/http/field.hpp>
#include <boost/beast/http/fields.hpp>

namespace xrpl::test {

class RawTransport_test : public beast::unit_test::Suite
{
    void
    testAKeptConnectionOpensAgainAfterAReplyThatEndsIt()
    {
        testcase("A kept HTTP connection opens again after a reply that ends it");

        using namespace jtx;

        Env env{*this};
        RawHttpConnection http{env};
        auto const ping = to_string(makeRequest("ping"));
        auto const served = [](RawReply const& reply) {
            return reply.status == kOk && reply.body.contains(R"("status":"success")");
        };

        BEAST_EXPECT(served(http.post(ping)));
        BEAST_EXPECT(served(http.post(ping)));
        BEAST_EXPECT(http.connects() == 1);

        // The server closes the connection after the reply to a request that asks for it.
        boost::beast::http::fields close;
        close.set(boost::beast::http::field::connection, "close");
        BEAST_EXPECT(served(http.post(ping, close)));

        BEAST_EXPECT(served(http.post(ping)));
        BEAST_EXPECT(http.connects() == 2);
    }

public:
    void
    run() override
    {
        testAKeptConnectionOpensAgainAfterAReplyThatEndsIt();
    }
};

BEAST_DEFINE_TESTSUITE(RawTransport, jtx, xrpl);

}  // namespace xrpl::test
