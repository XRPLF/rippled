#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/manifest.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/main/Application.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Manifest.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace xrpl::test {

using namespace jtx;

// What a peer is charged for a manifests message, by the number of its
// entries. The suite UOVPeerGate has the cases for the entries themselves.
class TMManifests_test : public beast::unit_test::Suite
{
    void
    testEmpty()
    {
        testcase("A manifests message with no entry is charged as useless data");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);

        peer->onMessage(std::make_shared<protocol::TMManifests>());
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeUselessData, peer->feeCharge().toString());
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testOversize()
    {
        testcase("A manifests message with 101 entries is charged as a moderate burden");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);

        // No entry is a manifest. The limit before the charge is 100 entries.
        auto const m = std::make_shared<protocol::TMManifests>();
        for (std::size_t i = 0; i < 101; ++i)
            m->add_list()->set_stobject("x");

        peer->onMessage(m);
        BEAST_EXPECTS(
            peer->feeCharge() == resource::kFeeModerateBurdenPeer, peer->feeCharge().toString());

        // The entries that are not manifests add one charge for the message.
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges().size() == 1 && peer->charges().front() == resource::kFeeInvalidData,
            chargesText(peer->charges()));
    }

    void
    testAccepted()
    {
        testcase("A manifests message with one manifest is applied with no charge");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        Account const master{"master"};
        Account const ephemeral{"ephemeral"};
        auto const& manifests = env.app().getValidatorManifests();
        BEAST_EXPECT(!manifests.getSequence(master.pk()));

        auto const m = std::make_shared<protocol::TMManifests>();
        m->add_list()->set_stobject(makeManifest(master, ephemeral, 1));

        peer->onMessage(m);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());

        env.app().getJobQueue().rendezvous();
        auto const sequence = manifests.getSequence(master.pk());
        BEAST_EXPECTS(sequence == 1u, sequence ? std::to_string(*sequence) : "none");
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    run() override
    {
        testEmpty();
        testOversize();
        testAccepted();
    }
};

BEAST_DEFINE_TESTSUITE(TMManifests, overlay, xrpl);

}  // namespace xrpl::test
