#include <test/jtx/Account.h>
#include <test/jtx/Env.h>
#include <test/jtx/JTx.h>
#include <test/jtx/TestHelpers.h>
#include <test/jtx/amount.h>
#include <test/jtx/balance.h>  // IWYU pragma: keep
#include <test/jtx/envconfig.h>
#include <test/jtx/last_ledger_sequence.h>
#include <test/jtx/manifest.h>
#include <test/jtx/pay.h>
#include <test/jtx/pqkey.h>
#include <test/jtx/sig.h>
#include <test/jtx/sponsor.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/app/ledger/LedgerMaster.h>
#include <xrpld/overlay/Cluster.h>
#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/Handshake.h>

#include <xrpl/basics/Number.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/core/HashRouter.h>
#include <xrpl/core/JobQueue.h>
#include <xrpl/core/NetworkIDService.h>
#include <xrpl/protocol/AccountID.h>
#include <xrpl/protocol/Feature.h>
#include <xrpl/protocol/Indexes.h>
#include <xrpl/protocol/KeyType.h>
#include <xrpl/protocol/PQPublicKey.h>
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
#include <xrpl/server/Manifest.h>
#include <xrpl/tx/transactors/system/SetManifest.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

using namespace jtx;

class TMTransaction_test : public beast::unit_test::Suite
{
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

    // Whether `peer` was sent `stx` in a transaction message.
    static bool
    sentTo(CapturePeer const& peer, STTx const& stx)
    {
        Serializer s;
        stx.add(s);
        std::string const raw(static_cast<char const*>(s.data()), s.size());
        return std::ranges::any_of(peer.sent(), [&raw](std::shared_ptr<Message> const& m) {
            auto const& buffer = m->getBuffer(compression::Compressed::Off);
            constexpr std::size_t kHeaderBytes = 6;
            if (buffer.size() < kHeaderBytes ||
                ((buffer[4] << 8) | buffer[5]) != protocol::mtTRANSACTION)
                return false;
            protocol::TMTransaction message;
            return message.ParseFromArray(
                       buffer.data() + kHeaderBytes,
                       static_cast<int>(buffer.size() - kHeaderBytes)) &&
                message.rawtransaction() == raw;
        });
    }

    void
    testKeyReference()
    {
        testcase("Signature by an account reference");

        Env env{*this};
        Account const alice{"alice", KeyType::Dilithium};
        Account const bob{"bob"};
        env.fund(XRP(10'000), noripple(alice), bob);
        env.close();

        // A reference to a random key id, which no PQPublicKey entry holds: the signature is not
        // verified. The peer is charged, and the transaction is neither applied nor relayed, nor
        // marked bad.
        {
            STTx local = *env.jt(pay(alice, bob, XRP(1)), pqkey::Sig(alice)).stx;
            local.setFieldVL(sfSigningPubKey, pq::makeAccountReference(AccountID{0x5A}));
            Serializer bytes;
            local.add(bytes);
            SerialIter sit{bytes.slice()};
            STTx const stx{sit};

            auto const observer = makeCapturePeer(env);
            auto const peer = makeCapturePeer(env);
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeUselessData});
            BEAST_EXPECT(!markedBad(env, stx));
            BEAST_EXPECT(!env.current()->txExists(stx.getTransactionID()));
            BEAST_EXPECT(!sentTo(*observer, stx));
        }

        // alice's key published in the open ledger only: the reference resolves there, so the
        // transaction is applied and relayed, and the peer is not charged.
        env(pqkey::set(alice, pqkey::keyForm(alice)), pqkey::Sig(alice), pqkey::setFee(env));
        BEAST_EXPECT(!env.closed()->exists(keylet::pqPublicKey(alice.id())));
        {
            STTx const stx = *env.jt(pay(alice, bob, XRP(2)), pqkey::Sig(alice)).stx;
            auto const observer = makeCapturePeer(env);
            auto const peer = makeCapturePeer(env);
            relay(env, *peer, stx);
            BEAST_EXPECT(peer->charges().empty());
            BEAST_EXPECT(env.current()->txExists(stx.getTransactionID()));
            BEAST_EXPECT(sentTo(*observer, stx));
        }
        env.close();
        env.require(Balance(bob, XRP(10'002)));
    }

    void
    testKeySignature()
    {
        testcase("A PQKeySet with a PQKeySignature of another key");

        Env env{*this};
        Account const alice{"alice"};
        Account const key{"key", KeyType::Dilithium};
        Account const other{"other", KeyType::Dilithium};
        env.fund(XRP(10'000), alice);
        env.close();

        // alice's TxnSignature verifies; the PQKeySignature does not. The peer is charged for
        // an invalid signature, and the transaction is marked bad and neither applied nor
        // relayed.
        STTx const stx = *env.jt(pqkey::set(alice, pqkey::keyForm(key)),
                                 pqkey::KeySig(other),
                                 pqkey::setFee(env))
                              .stx;
        auto const observer = makeCapturePeer(env);
        auto const peer = makeCapturePeer(env);
        relay(env, *peer, stx);
        BEAST_EXPECT(peer->charges() == std::vector{resource::kFeeInvalidSignature});
        BEAST_EXPECT(markedBad(env, stx));
        BEAST_EXPECT(!env.current()->txExists(stx.getTransactionID()));
        BEAST_EXPECT(!sentTo(*observer, stx));
        env.close();
        BEAST_EXPECT(!env.le(keylet::pqPublicKey(key.id())));
    }

    void
    run() override
    {
        testFailureDeserializingTransactionIsCharged();
        testExpired();
        testPseudoTransaction();
        testClusterPeer();
        testBadSignatureVerdict();
        testKeyReference();
        testKeySignature();
    }
};

BEAST_DEFINE_TESTSUITE(TMTransaction, overlay, xrpl);

}  // namespace xrpl::test
