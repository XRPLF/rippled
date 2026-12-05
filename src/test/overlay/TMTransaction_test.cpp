#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/amount.h>
#include <test/jtx/envconfig.h>
#include <test/jtx/last_ledger_sequence.h>
#include <test/jtx/memo.h>
#include <test/jtx/noop.h>
#include <test/jtx/seq.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/NetworkOPs.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

class TMTransaction_test : public beast::unit_test::Suite
{
    using Charges = std::vector<resource::Charge>;

    // The message a peer sends for the transaction `tx`.
    static std::shared_ptr<protocol::TMTransaction>
    message(STObject const& tx)
    {
        Serializer s;
        tx.add(s);
        auto const m = std::make_shared<protocol::TMTransaction>();
        m->set_status(protocol::tsNEW);
        m->set_rawtransaction(s.data(), s.size());
        return m;
    }

    // A copy of `tx` with one bit of its signature changed, so the signature
    // does not verify.
    static std::shared_ptr<STTx const>
    forge(STTx const& tx)
    {
        STObject obj{tx};
        auto sig = obj.getFieldVL(sfTxnSignature);
        sig.back() ^= 1;
        obj.setFieldVL(sfTxnSignature, sig);

        Serializer s;
        obj.add(s);
        SerialIter sit{s.slice()};
        return std::make_shared<STTx const>(std::ref(sit));
    }

    // An amendment pseudo-transaction for the ledger `seq`.
    static STTx
    pseudoTx(std::uint32_t seq)
    {
        return STTx(ttAMENDMENT, [seq](auto& obj) {
            obj.setAccountID(sfAccount, AccountID());
            obj.setFieldH256(sfAmendment, UInt256(2));
            obj.setFieldU32(sfLedgerSequence, seq);
        });
    }

    // The handshake request of a peer that enables transaction reduce-relay.
    static HttpRequestType
    reduceRelayRequest()
    {
        HttpRequestType request;
        request.insert("X-Protocol-Ctl", makeFeaturesRequestHeader(false, false, true, false));
        return request;
    }

    void
    testFailureDeserializingTransactionIsCharged()
    {
        testcase("Undeserializable Transaction Is Charged");

        Env env{*this, envconfig()};

        auto const peer = makeCapturePeer(env);
        auto const tx = std::make_shared<protocol::TMTransaction>();
        tx->set_status(protocol::tsNEW);

        // Bytes that are not a serialized transaction, so deserialization fails.
        tx->set_rawtransaction("\x01\x02\x03", 3);

        peer->onMessage(tx);
        BEAST_EXPECT(peer->feeCharge() == resource::kFeeInvalidData);
    }

    void
    testDiverged()
    {
        testcase("A transaction from a diverged peer is ignored");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // A peer whose ledger is more than 128 ledgers from the validated
        // ledger is diverged.
        auto const peer = makeCapturePeer(env);
        divergePeer(env, *peer);

        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        peer->onMessage(message(*tx));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testNeedNetworkLedger()
    {
        testcase("A transaction is ignored while the server needs a network ledger");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);
        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        // The close queued a job that clears the flag (LedgerMaster::doAdvance).
        // It must end before the flag is set.
        env.app().getJobQueue().rendezvous();
        env.app().getOPs().setNeedNetworkLedger();
        peer->onMessage(message(*tx));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));

        env.app().getOPs().clearNeedNetworkLedger();
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testKnownBad()
    {
        testcase("A transaction known to be bad is charged as useless data");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);
        auto const signedTx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(signedTx))
            return;
        auto const forged = forge(*signedTx);
        auto& router = env.app().getHashRouter();

        // The first relay fails the signature check, which marks the
        // transaction bad.
        peer->onMessage(message(*forged));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeInvalidSignature},
            chargesText(peer->charges()));
        BEAST_EXPECT(any(router.getFlags(forged->getTransactionID()) & HashRouterFlags::BAD));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());

        // The second relay is refused before any check.
        peer->onMessage(message(*forged));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeUselessData, peer->feeCharge().toString());
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeInvalidSignature},
            chargesText(peer->charges()));
    }

    void
    testDuplicate()
    {
        testcase("A transaction sent twice is processed once");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // `PeerImp` decides `txReduceRelayEnabled()` in its constructor, from
        // the config and the handshake header, so set this first.
        env.app().config().txReduceRelayEnable = true;
        auto const reducing = makeCapturePeer(env, std::nullopt, reduceRelayRequest());
        auto const plain = makeCapturePeer(env);
        BEAST_EXPECT(reducing->txReduceRelayEnabled());
        BEAST_EXPECT(!plain->txReduceRelayEnabled());

        auto const seq = env.seq(alice);
        auto const first = env.jt(noop(alice)).stx;
        auto const second = env.jt(noop(alice), Seq(seq + 1)).stx;
        if (!BEAST_EXPECT(first) || !BEAST_EXPECT(second))
            return;

        // Each peer sends its transaction twice. The second message of each
        // is a duplicate, with or without transaction reduce-relay.
        for (auto const& [peer, tx] : {std::pair{reducing, first}, std::pair{plain, second}})
        {
            peer->onMessage(message(*tx));
            env.app().getJobQueue().rendezvous();
            peer->onMessage(message(*tx));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        }

        BEAST_EXPECTS(env.seq(alice) == seq + 2, std::to_string(env.seq(alice)));
        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 2, std::to_string(env.seq(alice)));
    }

    void
    testClusterDeferred()
    {
        testcase("A deferred transaction from a cluster peer is applied");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        PublicKey const memberKey = randomKeyPair(KeyType::Secp256k1).first;
        BEAST_EXPECT(env.app().getCluster().update(memberKey, "member"));
        auto const peer = makeCapturePeer(env, memberKey);
        BEAST_EXPECT(peer->cluster());

        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        auto const m = message(*tx);
        m->set_deferred(true);
        peer->onMessage(m);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
    }

    void
    testClusterOnValidator()
    {
        testcase("A validator checks the signature of a cluster peer's transaction");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{
            *this,
            envconfig(validator, ""),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();
        BEAST_EXPECT(env.app().getValidationPublicKey());

        PublicKey const memberKey = randomKeyPair(KeyType::Secp256k1).first;
        BEAST_EXPECT(env.app().getCluster().update(memberKey, "member"));
        auto const peer = makeCapturePeer(env, memberKey);
        BEAST_EXPECT(peer->cluster());

        auto const signedTx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(signedTx))
            return;
        auto const forged = forge(*signedTx);
        auto const seq = env.seq(alice);

        peer->onMessage(message(*forged));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeInvalidSignature},
            chargesText(peer->charges()));
        BEAST_EXPECT(any(
            env.app().getHashRouter().getFlags(forged->getTransactionID()) & HashRouterFlags::BAD));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testOldValidatedLedger()
    {
        testcase("A transaction is not processed while the validated ledger is old");
        using namespace std::chrono_literals;

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);
        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        // The clock moves 5 minutes with no new validated ledger. The limit
        // is 4 minutes.
        env.timeKeeper().set(env.timeKeeper().now() + 5min);
        peer->onMessage(message(*tx));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
        BEAST_EXPECTS(peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testExpired()
    {
        testcase("An expired transaction is marked bad and charged");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);

        // The validated ledger is past ledger 1.
        auto const tx = env.jt(noop(alice), LastLedgerSeq(1)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        peer->onMessage(message(*tx));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeUselessData}, chargesText(peer->charges()));
        BEAST_EXPECT(
            any(env.app().getHashRouter().getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testPseudoTx()
    {
        testcase("A pseudo-transaction is cached and not applied");

        // Sent as one transaction message: the peer is charged.
        {
            // The log text is not checked. The sink is at Trace so that every
            // log statement of the handler runs.
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            env.close();

            auto const peer = makeCapturePeer(env);
            auto const tx = pseudoTx(env.closed()->header().seq + 1);
            auto const id = tx.getTransactionID();

            peer->onMessage(message(tx));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(
                peer->charges() == Charges{resource::kFeeUselessData},
                chargesText(peer->charges()));
            BEAST_EXPECT(env.app().getMasterTransaction().fetchFromCache(id) != nullptr);
            // The handler asked the router to relay the ID, so the router
            // refuses a second request inside its relay time.
            BEAST_EXPECT(!env.app().getHashRouter().shouldRelay(id));
        }

        // Sent in a batch by a peer with transaction reduce-relay: no charge.
        {
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            env.close();

            // `PeerImp` decides `txReduceRelayEnabled()` in its constructor,
            // from the config and the handshake header, so set this first.
            env.app().config().txReduceRelayEnable = true;
            auto const peer = makeCapturePeer(env, std::nullopt, reduceRelayRequest());
            auto const tx = pseudoTx(env.closed()->header().seq + 1);
            auto const id = tx.getTransactionID();

            auto const batch = std::make_shared<protocol::TMTransactions>();
            *batch->add_transactions() = *message(tx);
            peer->onMessage(batch);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
            BEAST_EXPECTS(
                peer->feeCharge() == resource::kFeeTrivialPeer, peer->feeCharge().toString());
            BEAST_EXPECT(env.app().getMasterTransaction().fetchFromCache(id) != nullptr);
        }

        // The router relayed the ID before the message arrived: the handler
        // caches the pseudo-transaction and charges the peer.
        {
            std::string logs;
            Env env{
                *this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
            env.close();

            auto const peer = makeCapturePeer(env);
            auto const tx = pseudoTx(env.closed()->header().seq + 1);
            auto const id = tx.getTransactionID();
            BEAST_EXPECT(env.app().getHashRouter().shouldRelay(id));

            peer->onMessage(message(tx));
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECTS(
                peer->charges() == Charges{resource::kFeeUselessData},
                chargesText(peer->charges()));
            BEAST_EXPECT(env.app().getMasterTransaction().fetchFromCache(id) != nullptr);
        }
    }

    void
    testLocalChecksReason()
    {
        testcase("A transaction that fails the local checks is charged");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);

        // RFC 3986 does not allow a space in a URL, so this MemoType fails the
        // local checks. The signature of the transaction is good.
        auto const tx = env.jt(noop(alice), MemoType(" ")).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        peer->onMessage(message(*tx));
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(
            peer->charges() == Charges{resource::kFeeInvalidSignature},
            chargesText(peer->charges()));
        BEAST_EXPECT(
            any(env.app().getHashRouter().getFlags(tx->getTransactionID()) & HashRouterFlags::BAD));

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    run() override
    {
        testFailureDeserializingTransactionIsCharged();
        testDiverged();
        testNeedNetworkLedger();
        testKnownBad();
        testDuplicate();
        testClusterDeferred();
        testClusterOnValidator();
        testOldValidatedLedger();
        testExpired();
        testPseudoTx();
        testLocalChecksReason();
    }
};

BEAST_DEFINE_TESTSUITE(TMTransaction, overlay, xrpl);

}  // namespace xrpl::test
