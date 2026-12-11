#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/envconfig.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/consensus/RCLValidations.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/app/misc/ValidatorList.h>
#include <xrpld/core/Config.h>
#include <xrpld/core/TimeKeeper.h>

#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/basics/chrono.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/config/Constants.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STValidation.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/digest.h>
#include <xrpl/protocol/tokens.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/LoadFeeTrack.h>

#include <xrpl.pb.h>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

// The paths of the validation handler that do not depend on the key type. The
// suite UOVPeerGate has the cases for a uov validator reference.
class TMValidation_test : public beast::unit_test::Suite
{
    using Charges = std::vector<resource::Charge>;
    using Keys = std::pair<PublicKey, SecretKey>;

    // A validation of the last closed ledger, signed at `signTime` by the
    // secp256k1 key pair `keys`.
    static std::shared_ptr<STValidation>
    makeValidation(Env& env, Keys const& keys, NetClock::time_point signTime)
    {
        auto const closed = env.closed();
        return std::make_shared<STValidation>(
            signTime, keys.first, keys.second, calcNodeID(keys.first), [&closed](STValidation& v) {
                v.setFieldU32(sfLedgerSequence, closed->header().seq);
                v.setFieldH256(sfLedgerHash, closed->header().hash);
            });
    }

    // A validation of the last closed ledger, signed now.
    static std::shared_ptr<STValidation>
    makeValidation(Env& env, Keys const& keys)
    {
        return makeValidation(env, keys, env.app().getTimeKeeper().closeTime());
    }

    // The message a peer sends for the validation `val`.
    static std::shared_ptr<protocol::TMValidation>
    message(STValidation const& val)
    {
        Serializer s;
        val.add(s);
        auto const m = std::make_shared<protocol::TMValidation>();
        m->set_validation(s.data(), s.size());
        return m;
    }

    // The key the HashRouter suppresses the validation message `m` by.
    static UInt256
    suppression(protocol::TMValidation const& m)
    {
        return validationUniqueId(makeSlice(m.validation()));
    }

    void
    testTooSmall()
    {
        testcase("A validation of 49 bytes is charged as a malformed request");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);

        auto const m = std::make_shared<protocol::TMValidation>();
        m->set_validation(std::string(49, 'x'));
        peer->onMessage(m);
        BEAST_EXPECTS(
            peer->feeCharge() == resource::kFeeMalformedRequest, peer->feeCharge().toString());
        BEAST_EXPECT(!suppressed(env, suppression(*m)));
    }

    void
    testEd25519Signer()
    {
        testcase("A validation with an Ed25519 signing key is charged as invalid data");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);

        // A validation cannot be signed with an Ed25519 key, so the key
        // replaces the one of a signed validation.
        auto const val = makeValidation(env, randomKeyPair(KeyType::Secp256k1));
        auto const ed = randomKeyPair(KeyType::Ed25519).first;
        val->setFieldVL(sfSigningPubKey, ed.slice());

        auto const m = message(*val);
        peer->onMessage(m);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeInvalidData, peer->feeCharge().toString());
        // The handler adds the key of a validation before it reads the validation.
        BEAST_EXPECT(suppressed(env, suppression(*m)));
    }

    void
    testNotCurrent()
    {
        testcase("A validation signed 10 minutes ago is charged as useless data");
        using namespace std::chrono_literals;

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        // Move the clock so that a time 10 minutes ago is after the epoch.
        env.close(env.now() + 1h);
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        // A validation is current for 3 minutes after its sign time.
        auto const val = makeValidation(env, keys, env.app().getTimeKeeper().closeTime() - 10min);
        auto const m = message(*val);
        peer->onMessage(m);
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeUselessData, peer->feeCharge().toString());
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        // The handler adds the key of a validation before it reads the validation.
        BEAST_EXPECT(suppressed(env, suppression(*m)));
    }

    void
    testUntrustedDropped()
    {
        testcase("An untrusted validation is dropped when the config says so");

        std::string logs;
        Env env{
            *this,
            envconfig([](std::unique_ptr<Config> cfg) {
                cfg->relayUntrustedValidations = -1;
                return cfg;
            }),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        auto const m = message(*makeValidation(env, keys));
        peer->onMessage(m);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        // The handler adds the key of a validation before it reads the validation.
        BEAST_EXPECT(suppressed(env, suppression(*m)));
    }

    void
    testDuplicate()
    {
        testcase("A validation sent twice is checked once");

        // A valid untrusted validation is relayed once.
        {
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            auto const peer = makeCapturePeer(env);
            auto const other = makeCapturePeer(env);
            auto const keys = randomKeyPair(KeyType::Secp256k1);

            auto const m = message(*makeValidation(env, keys));
            peer->onMessage(m);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 1,
                std::to_string(relayCount(env, *other, keys.first)));

            peer->onMessage(m);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 1,
                std::to_string(relayCount(env, *other, keys.first)));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        }

        // A validation whose signature does not verify is charged once.
        {
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            auto const peer = makeCapturePeer(env);
            auto const other = makeCapturePeer(env);
            auto const keys = randomKeyPair(KeyType::Secp256k1);

            // One bit of the last signature byte changes.
            auto const val = makeValidation(env, keys);
            auto sig = val->getFieldVL(sfSignature);
            sig.back() ^= 1;
            val->setFieldVL(sfSignature, sig);

            auto const m = message(*val);
            peer->onMessage(m);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(
                peer->charges() == Charges{resource::kFeeInvalidSignature},
                chargesText(peer->charges()));

            peer->onMessage(m);
            BEAST_EXPECTS(
                relayCount(env, *other, keys.first) == 0,
                std::to_string(relayCount(env, *other, keys.first)));
            BEAST_EXPECTS(
                peer->charges() == Charges{resource::kFeeInvalidSignature},
                chargesText(peer->charges()));
        }
    }

    void
    testLoaded()
    {
        testcase("A loaded server relays a trusted validation and no untrusted one");

        auto const trustedKeys = randomKeyPair(KeyType::Secp256k1);
        std::string logs;
        Env env{
            *this,
            envconfig([&trustedKeys](std::unique_ptr<Config> cfg) {
                cfg->section(Sections::kValidators)
                    .append(toBase58(TokenType::NodePublic, trustedKeys.first));
                return cfg;
            }),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        // A close makes the trusted set from the configured validators.
        env.close();
        BEAST_EXPECT(env.app().getValidators().trusted(trustedKeys.first));

        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const untrustedKeys = randomKeyPair(KeyType::Secp256k1);

        env.app().getFeeTrack().raiseLocalFee();
        BEAST_EXPECT(env.app().getFeeTrack().isLoadedLocal());

        auto const untrusted = message(*makeValidation(env, untrustedKeys));
        peer->onMessage(untrusted);
        BEAST_EXPECTS(
            relayCount(env, *other, untrustedKeys.first) == 0,
            std::to_string(relayCount(env, *other, untrustedKeys.first)));
        BEAST_EXPECT(suppressed(env, suppression(*untrusted)));

        auto const trusted = message(*makeValidation(env, trustedKeys));
        peer->onMessage(trusted);
        BEAST_EXPECTS(
            relayCount(env, *other, trustedKeys.first) == 1,
            std::to_string(relayCount(env, *other, trustedKeys.first)));

        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testDiverged()
    {
        testcase("An untrusted validation from a diverged peer is dropped");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        // The peer's ledger is compared only with a validated ledger that is
        // less than 2 minutes old.
        env.close();
        auto const peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);

        // A peer whose ledger is more than 128 ledgers from the validated
        // ledger is diverged.
        divergePeer(env, *peer);

        auto const m = message(*makeValidation(env, keys));
        peer->onMessage(m);
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECT(suppressed(env, suppression(*m)));
    }

    void
    testPeerGoneBeforeCheck()
    {
        testcase("A validation is not checked after its peer is gone");

        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        auto peer = makeCapturePeer(env);
        auto const other = makeCapturePeer(env);
        auto const keys = randomKeyPair(KeyType::Secp256k1);
        auto const m = message(*makeValidation(env, keys));

        // The job that checks the validation waits while the peer goes.
        JobQueueHold hold{env};
        peer->onMessage(m);
        std::weak_ptr<CapturePeer> const gone = peer;
        peer.reset();
        BEAST_EXPECT(gone.expired());

        hold.release();
        BEAST_EXPECTS(
            relayCount(env, *other, keys.first) == 0,
            std::to_string(relayCount(env, *other, keys.first)));
        BEAST_EXPECT(suppressed(env, suppression(*m)));
    }

    void
    run() override
    {
        testTooSmall();
        testEd25519Signer();
        testNotCurrent();
        testUntrustedDropped();
        testDuplicate();
        testLoaded();
        testDiverged();
        testPeerGoneBeforeCheck();
    }
};

BEAST_DEFINE_TESTSUITE(TMValidation, overlay, xrpl);

}  // namespace xrpl::test
