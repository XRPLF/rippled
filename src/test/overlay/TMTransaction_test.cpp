#include <test/jtx/Account.h>
#include <test/jtx/CaptureLogs.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/last_ledger_sequence.h>
#include <test/jtx/manifest.h>
#include <test/jtx/memo.h>
#include <test/jtx/noop.h>
#include <test/jtx/pay.h>
#include <test/jtx/seq.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/app/ledger/TransactionMaster.h>
#include <xrpld/app/main/Application.h>
#include <xrpld/core/Config.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/Overlay.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/beast/utility/Journal.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/protocol/SField.h>
#include <xrpl/protocol/STObject.h>
#include <xrpl/protocol/STTx.h>
#include <xrpl/protocol/SecretKey.h>
#include <xrpl/protocol/Serializer.h>
#include <xrpl/protocol/TxFlags.h>
#include <xrpl/protocol/TxFormats.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>
#include <xrpl/server/Handoff.h>
#include <xrpl/server/LoadFeeTrack.h>
#include <xrpl/server/Manifest.h>
#include <xrpl/server/NetworkOPs.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <xrpl.pb.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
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

    // Gives `stx` to `peer` as a transaction message from the network and
    // waits for the job that checks it.
    static void
    relay(Env& env, CapturePeer& peer, STTx const& stx)
    {
        Serializer s;
        stx.add(s);
        auto const message = std::make_shared<protocol::TMTransaction>();
        message->set_rawtransaction(s.data(), s.size());
        message->set_status(protocol::tsNEW);
        peer.onMessage(message);
        env.app().getJobQueue().rendezvous();
    }

    static bool
    markedBad(Env& env, STTx const& stx)
    {
        return any(
            env.app().getHashRouter().getFlags(stx.getTransactionID()) & HashRouterFlags::BAD);
    }

    // `jt` with changed bits in its TxnSignature.
    static STTx
    forged(JTx const& jt)
    {
        STTx local = *jt.stx;
        auto badSig = local.getFieldVL(sfTxnSignature);
        badSig[20] ^= 0xAA;
        local.setFieldVL(sfTxnSignature, badSig);
        // An STTx keeps the ID of its bytes at construction, so parse the
        // changed bytes to get the ID that the receiver computes.
        Serializer s;
        local.add(s);
        SerialIter sit{s.slice()};
        return STTx{sit};
    }

    void
    testExpired()
    {
        testcase("Expired transaction is marked bad and charged");

        Env env{*this};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();
        env.close();
        auto const validIndex = env.app().getLedgerMaster().getValidLedgerIndex();
        BEAST_EXPECTS(validIndex > 1, std::to_string(validIndex));

        // LastLedgerSequence is before the last validated ledger.
        {
            auto const peer = makeCapturePeer(env);
            JTx const jt = env.jt(pay(alice, bob, XRP(1)), LastLedgerSeq(1));
            relay(env, *peer, *jt.stx);
            BEAST_EXPECT(markedBad(env, *jt.stx));
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeUselessData});
            env.close();
            env.require(Balance(bob, XRP(10'000)));
        }

        // LastLedgerSequence is after it: the transaction is applied.
        {
            auto const peer = makeCapturePeer(env);
            JTx const jt = env.jt(pay(alice, bob, XRP(2)), LastLedgerSeq(validIndex + 100));
            relay(env, *peer, *jt.stx);
            BEAST_EXPECT(!markedBad(env, *jt.stx));
            BEAST_EXPECT(peer->charges().empty());
            env.close();
            env.require(Balance(bob, XRP(10'002)));
        }
    }

    void
    testPseudoTransaction()
    {
        testcase("Pseudo-transaction is not processed");

        Env env{*this};
        env.close();

        // Each pseudo-transaction has its own ledger sequence, so each has
        // its own ID.
        auto const amendment = [](std::uint32_t sequence) {
            return STTx{ttAMENDMENT, [sequence](auto& obj) {
                            obj.setAccountID(sfAccount, AccountID());
                            obj.setFieldH256(sfAmendment, UInt256(2));
                            obj.setFieldU32(sfLedgerSequence, sequence);
                        }};
        };

        // A peer that sends one alone is charged.
        {
            auto const peer = makeCapturePeer(env);
            auto const stx = amendment(100);
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeUselessData});
            BEAST_EXPECT(!markedBad(env, stx));
        }

        // The same holds for an ID that this server already relayed.
        {
            auto const peer = makeCapturePeer(env);
            auto const stx = amendment(101);
            BEAST_EXPECT(env.app().getHashRouter().shouldRelay(stx.getTransactionID()));
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeUselessData});
        }

        // A peer that sends one in a list of transactions is not charged.
        {
            // `PeerImp` decides `txReduceRelayEnabled()` in its constructor,
            // from the config and the handshake header, so set this first.
            env.app().config().txReduceRelayEnable = true;
            HttpRequestType request;
            request.insert("X-Protocol-Ctl", makeFeaturesRequestHeader(false, false, true, false));
            auto const peer = makeCapturePeer(env, std::nullopt, std::move(request));

            auto const stx = amendment(102);
            Serializer s;
            stx.add(s);
            auto const list = std::make_shared<protocol::TMTransactions>();
            auto* const entry = list->add_transactions();
            entry->set_rawtransaction(s.data(), s.size());
            entry->set_status(protocol::tsNEW);
            peer->onMessage(list);
            env.app().getJobQueue().rendezvous();
            BEAST_EXPECT(peer->charges().empty());
            BEAST_EXPECT(!markedBad(env, stx));
        }
    }

    void
    testClusterPeer()
    {
        testcase("Cluster peer");

        Env env{*this, envconfig(networkID, kManifestTestNetworkID)};
        Account const alice{"alice"};
        Account const bob{"bob"};
        Account const master{"master", KeyType::Ed25519};
        Account const ephemeral{"ephemeral", KeyType::Ed25519};
        env.fund(XRP(10'000), alice, bob, master);
        env.close();

        auto const key = PublicKey(std::get<0>(randomKeyPair(KeyType::Ed25519)));
        BEAST_EXPECT(env.app().getCluster().update(key, "cluster"));
        auto const peer = makeCapturePeer(env, key);
        BEAST_EXPECT(peer->cluster());

        // This server is not a validator, so it does not check the signature
        // of a transaction from a cluster peer: a transaction with a changed
        // signature is applied to the open ledger, and the peer is not
        // charged.
        {
            STTx const stx = forged(env.jt(pay(alice, bob, XRP(1))));
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges().empty());
            BEAST_EXPECT(!markedBad(env, stx));
            env.require(Balance(bob, XRP(10'001)));
        }

        // No verdict is forced for a SetManifest. Its manifest is verified,
        // and one with a changed signature is refused and charged.
        {
            auto manifest = makeManifest(master, ephemeral, 1);
            manifest[manifest.size() - 1] ^= 0xFF;
            SerialIter manifestIter{makeSlice(manifest)};
            STObject const manifestObject{manifestIter, sfManifest};
            auto const fee = canonicalSetManifestFee(env.current()->fees().base, manifestObject);
            if (!BEAST_EXPECT(fee))
                return;
            STTx const stx{ttMANIFEST_SET, [&](STObject& obj) {
                               obj.setAccountID(sfAccount, master.id());
                               obj.setFieldU32(sfSequence, env.seq(master));
                               obj.setFieldU32(
                                   sfNetworkID, env.app().getNetworkIDService().getNetworkID());
                               obj.setFieldAmount(sfFee, *fee);
                               obj.setFieldVL(sfSigningPubKey, Blob{});
                               obj.setFieldVL(sfTxnSignature, Blob{});
                               obj.peekFieldObject(sfManifest) = manifestObject;
                           }};
            relay(env, *peer, stx);
            BEAST_EXPECT(markedBad(env, stx));
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeInvalidSignature});
            env.close();
            BEAST_EXPECT(!env.le(keylet::manifest(master.pk())));
        }
    }

    void
    testBadSignatureVerdict()
    {
        testcase("Bad signature verdict before fixCleanup3_4_0");

        Env env{*this, testableAmendments() - fixCleanup3_4_0};
        Account const alice{"alice"};
        Account const bob{"bob"};
        env.fund(XRP(10'000), alice, bob);
        env.close();

        // Relays `stx` from a new peer, checks the charge, and returns
        // whether the ID is marked bad.
        auto const relayedBad = [&](STTx const& stx) {
            auto const peer = makeCapturePeer(env);
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeInvalidSignature});
            return markedBad(env, stx);
        };

        // A transaction with no role signature: the verdict is final.
        BEAST_EXPECT(relayedBad(forged(env.jt(pay(alice, bob, XRP(1))))));

        // Before fixCleanup3_4_0 a transaction with a role signature can be
        // valid under the rules that follow, so its ID is not marked bad.
        BEAST_EXPECT(!relayedBad(forged(env.jt(
            pay(alice, bob, XRP(2)),
            sponsor::As(bob, spfSponsorFee),
            Sig(sfSponsorSignature, bob)))));
        BEAST_EXPECT(!relayedBad(forged(env.jt(
            loan::set(alice.id(), UInt256{1}, Number{1}), Sig(sfCounterpartySignature, bob)))));

        env.close();
        env.require(Balance(bob, XRP(10'000)));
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
    testExpiredWithLogs()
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
            // The handler does not relay a pseudo-transaction, so the router
            // holds no relay time for the ID.
            BEAST_EXPECT(env.app().getHashRouter().shouldRelay(id));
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
    testClusterNotDeferred()
    {
        testcase("A cluster peer's transaction that is not deferred is trusted");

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

        // The fee of the transaction is the base fee.
        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        // The second raise puts the local load fee at 320, against 256 with
        // no load. A transaction that is not trusted must then pay 320/256
        // of the base fee. A trusted one pays the base fee while the local
        // load fee is under 4 times the remote one.
        env.app().getFeeTrack().raiseLocalFee();
        env.app().getFeeTrack().raiseLocalFee();
        BEAST_EXPECT(env.app().getFeeTrack().isLoadedLocal());

        auto const m = message(*tx);
        m->set_deferred(false);
        peer->onMessage(m);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testJobQueueFull()
    {
        testcase("A transaction is not checked while too many wait to be checked");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{
            *this,
            envconfig([](std::unique_ptr<Config> cfg) {
                cfg->maxTransactions = Config::kMinJobQueueTx;
                return cfg;
            }),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto const peer = makeCapturePeer(env);
        auto const& overlay = env.app().getOverlay();
        auto const seq = env.seq(alice);

        // One more transaction than the limit waits, and then one more comes.
        static constexpr std::uint32_t kCount = Config::kMinJobQueueTx + 2;
        std::vector<std::shared_ptr<STTx const>> txs;
        for (std::uint32_t i = 0; i < kCount; ++i)
            txs.push_back(env.jt(noop(alice), Seq(seq + i)).stx);

        JobQueueHold hold{env};
        for (std::size_t i = 0; i + 1 < txs.size(); ++i)
            peer->onMessage(message(*txs[i]));
        BEAST_EXPECTS(
            overlay.getJqTransOverflow() == 0, std::to_string(overlay.getJqTransOverflow()));

        peer->onMessage(message(*txs.back()));
        BEAST_EXPECTS(
            overlay.getJqTransOverflow() == 1, std::to_string(overlay.getJqTransOverflow()));

        hold.release();
        env.app().getJobQueue().rendezvous();
        auto& master = env.app().getMasterTransaction();
        BEAST_EXPECT(master.fetchFromCache(txs.front()->getTransactionID()) != nullptr);
        BEAST_EXPECT(master.fetchFromCache(txs.back()->getTransactionID()) == nullptr);
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    testPeerGoneBeforeCheck()
    {
        testcase("A transaction is not checked after its peer is gone");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{*this, envconfig(), std::make_unique<CaptureLogs>(&logs), beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        auto peer = makeCapturePeer(env);
        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);

        // The job that checks the transaction waits while the peer goes.
        JobQueueHold hold{env};
        peer->onMessage(message(*tx));
        std::weak_ptr<CapturePeer> const gone = peer;
        peer.reset();
        BEAST_EXPECT(gone.expired());

        hold.release();
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
        BEAST_EXPECT(
            env.app().getMasterTransaction().fetchFromCache(tx->getTransactionID()) == nullptr);

        env.close();
        BEAST_EXPECTS(env.seq(alice) == seq, std::to_string(env.seq(alice)));
    }

    void
    testDuplicateInList()
    {
        testcase("A duplicate in a list of transactions keeps its queued hash");

        // The log text is not checked. The sink is at Trace so that every log
        // statement of the handler runs.
        std::string logs;
        Env env{
            *this,
            singleThreadIo(envconfig()),
            std::make_unique<CaptureLogs>(&logs),
            beast::Severity::Trace};
        Account const alice{"alice"};
        env.fund(XRP(10'000), alice);
        env.close();

        // `PeerImp` decides `txReduceRelayEnabled()` in its constructor, from
        // the config and the handshake header, so set this first.
        env.app().config().txReduceRelayEnable = true;
        auto const peer = makeCapturePeer(env, std::nullopt, reduceRelayRequest());
        BEAST_EXPECT(peer->txReduceRelayEnabled());

        auto const tx = env.jt(noop(alice)).stx;
        if (!BEAST_EXPECT(tx))
            return;
        auto const seq = env.seq(alice);
        auto const list = std::make_shared<protocol::TMTransactions>();
        *list->add_transactions() = *message(*tx);

        peer->onMessage(list);
        env.app().getJobQueue().rendezvous();
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));

        // The hash waits to be sent to the peer. A second list with the same
        // transaction is a duplicate. Only a duplicate that comes as one
        // transaction message erases the hash.
        peer->addTxQueue(tx->getTransactionID());
        peer->onMessage(list);
        env.app().getJobQueue().rendezvous();
        flushIo(env);
        auto const sent = peer->sent().size();

        peer->sendTxQueue();
        flushIo(env);
        BEAST_EXPECTS(peer->sent().size() == sent + 1, std::to_string(peer->sent().size()));
        BEAST_EXPECTS(env.seq(alice) == seq + 1, std::to_string(env.seq(alice)));
        BEAST_EXPECTS(peer->charges().empty(), chargesText(peer->charges()));
    }

    void
    run() override
    {
        testFailureDeserializingTransactionIsCharged();
        testExpired();
        testPseudoTransaction();
        testClusterPeer();
        testBadSignatureVerdict();
        testDiverged();
        testNeedNetworkLedger();
        testKnownBad();
        testDuplicate();
        testClusterDeferred();
        testClusterOnValidator();
        testOldValidatedLedger();
        testExpiredWithLogs();
        testPseudoTx();
        testLocalChecksReason();
        testClusterNotDeferred();
        testJobQueueFull();
        testPeerGoneBeforeCheck();
        testDuplicateInList();
    }
};

BEAST_DEFINE_TESTSUITE(TMTransaction, overlay, xrpl);

}  // namespace xrpl::test
