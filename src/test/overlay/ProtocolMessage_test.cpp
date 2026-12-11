#include <test/jtx/Env.h>
#include <test/overlay/CapturePeer.h>

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/MessageRejection.h>
#include <xrpld/overlay/detail/PeerImp.h>
#include <xrpld/overlay/detail/ProtocolMessage.h>

#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/resource/Charge.h>
#include <xrpl/resource/Fees.h>

#include <boost/asio/buffer.hpp>
#include <boost/beast/core/multi_buffer.hpp>
#include <boost/system/errc.hpp>

#include <xrpl.pb.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xrpl::test {

class ProtocolMessage_test : public beast::unit_test::Suite
{
    struct TestHandler
    {
        bool compression = false;
        // Whether the sender is in the cluster of the node. Only then is a TMCluster parsed.
        bool inCluster = false;
        int beginCount = 0;
        int messageCount = 0;
        int endCount = 0;
        int unknownCount = 0;
        std::uint16_t lastType = 0;
        // The protobuf name of the message that onMessage took last.
        std::string lastMessage;

        [[nodiscard]] bool
        compressionEnabled() const
        {
            return compression;
        }

        void
        onMessageUnknown(std::uint16_t type, std::size_t)
        {
            ++unknownCount;
            lastType = type;
        }

        void
        onMessageRejected(std::uint16_t type, RejectedSize const&, MessageRejection)
        {
            lastType = type;
        }

        void
        onMessageBegin(
            std::uint16_t type,
            std::shared_ptr<::google::protobuf::Message> const&,
            std::size_t,
            std::size_t,
            bool)
        {
            ++beginCount;
            lastType = type;
        }

        template <class T>
        void
        onMessage(std::shared_ptr<T> const& m)
        {
            ++messageCount;
            lastMessage = std::string{m->GetTypeName()};
        }

        void
        onMessageEnd(std::uint16_t, std::shared_ptr<::google::protobuf::Message> const&)
        {
            ++endCount;
        }

        [[nodiscard]] bool
        cluster() const
        {
            return inCluster;
        }
    };

    // Wire bytes: `type` (2 bytes) + unknown field tag (2 bytes) + length varint (2 bytes, as these
    // tests all use unknownFieldSize >= 128).
    static constexpr std::size_t kPingProtoOverheadWithUnknownLen = 6;
    static constexpr std::size_t kMinimumPingSizeWithEmptyUnknownField =
        compression::kHeaderBytes + kPingProtoOverheadWithUnknownLen;
    static constexpr std::size_t kMinimumPingSizeCompressedWithEmptyUnknownField =
        compression::kHeaderBytesCompressed + kPingProtoOverheadWithUnknownLen;

    static std::vector<std::uint8_t>
    makePingBuffer(std::size_t unknownFieldSize, bool compressed = false)
    {
        auto ping = protocol::TMPing{};
        ping.set_type(protocol::TMPing::ptPING);
        if (unknownFieldSize > 0)
        {
            ping.mutable_unknown_fields()->AddLengthDelimited(
                42, std::string(unknownFieldSize, 'A'));
        }

        if (!compressed)
        {
            auto m = Message{ping, protocol::mtPING};
            return m.getBuffer(compression::Compressed::Off);
        }

        // Message::compress() refuses to compress pings (mtPING is not in its
        // allow-list), so getBuffer(Compressed::On) would just return the
        // uncompressed bytes. Roll it by hand here to get a compressed
        // ping message on the wire.
        auto payload = std::string{};
        ping.SerializeToString(&payload);

        auto deflated = std::vector<std::uint8_t>{};
        auto const deflatedSize = compression::compress(
            payload.data(),
            payload.size(),
            [&](std::size_t sz) {
                deflated.resize(sz);
                return deflated.data();
            },
            compression::Algorithm::LZ4);
        deflated.resize(deflatedSize);

        auto const type = static_cast<std::uint16_t>(protocol::mtPING);
        auto buffer = std::vector<std::uint8_t>{};
        auto const pack = [&buffer](std::uint32_t value) {
            buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0x0F));
            buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
            buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
            buffer.push_back(static_cast<std::uint8_t>(value & 0xFF));
        };

        pack(static_cast<std::uint32_t>(deflated.size()));  // compressed payload size
        buffer.push_back(static_cast<std::uint8_t>((type >> 8) & 0xFF));
        buffer.push_back(static_cast<std::uint8_t>(type & 0xFF));
        pack(static_cast<std::uint32_t>(payload.size()));  // uncompressed size
        buffer[0] |= static_cast<std::uint8_t>(compression::Algorithm::LZ4);

        buffer.insert(buffer.end(), deflated.begin(), deflated.end());
        return buffer;
    }

    static std::optional<std::size_t>
    declaredPingSize(std::vector<std::uint8_t> const& buffer)
    {
        auto ec = boost::system::error_code{};
        auto const seq = std::array<boost::asio::const_buffer, 1>{boost::asio::buffer(buffer)};
        if (auto const header = xrpl::detail::parseMessageHeader(ec, seq, buffer.size()))
        {
            return header->uncompressedSize + header->headerSize;
        }
        return std::nullopt;
    }

    static std::pair<std::size_t, boost::system::error_code>
    invoke(std::vector<std::uint8_t> const& buffer, TestHandler& handler)
    {
        auto const seq = std::array<boost::asio::const_buffer, 1>{boost::asio::buffer(buffer)};
        return invokeProtocolMessage(seq, handler);
    }

    void
    testOversizedPingRejected()
    {
        testcase("oversized ping rejected before dispatch");

        auto const runLocalTest = [&](std::size_t size, bool compressed = false) {
            auto const buffer = makePingBuffer(size, compressed);
            auto const declared = declaredPingSize(buffer);
            if (BEAST_EXPECT(declared.has_value()))
                BEAST_EXPECT(*declared > kMaximumPingMessageSize);
            BEAST_EXPECT(buffer.size() < kMaximumMessageSize);

            auto handler = TestHandler{};
            handler.compression = compressed;
            auto const [bytes, ec] = invoke(buffer, handler);

            BEAST_EXPECT(ec == make_error_code(boost::system::errc::message_size));
            BEAST_EXPECT(bytes == 0);
            BEAST_EXPECT(handler.beginCount == 0);
            BEAST_EXPECT(handler.messageCount == 0);
            BEAST_EXPECT(handler.endCount == 0);
        };
        // Just over the cap, and comfortably over it.
        runLocalTest(kMaximumPingMessageSize + 1 - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest((2 * kMaximumPingMessageSize) - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest(
            kMaximumPingMessageSize + 1 - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
        runLocalTest(
            (2 * kMaximumPingMessageSize) - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
    }

    void
    testOversizedPingRejectedFromHeaderAlone()
    {
        testcase("oversized ping rejected from header alone");

        auto const runLocalTest = [&](std::size_t size, bool compressed = false) {
            auto const full = makePingBuffer(size, compressed);
            auto const headerSize =
                compressed ? compression::kHeaderBytesCompressed : compression::kHeaderBytes;

            // Only the header has arrived; the declared payload is still in flight.
            auto const headerOnly =
                std::vector<std::uint8_t>{full.begin(), full.begin() + headerSize};
            BEAST_EXPECT(headerOnly.size() < full.size());

            auto handler = TestHandler{};
            handler.compression = compressed;
            auto const [bytes, ec] = invoke(headerOnly, handler);

            BEAST_EXPECT(ec == make_error_code(boost::system::errc::message_size));
            BEAST_EXPECT(bytes == 0);
            BEAST_EXPECT(handler.beginCount == 0);
            BEAST_EXPECT(handler.messageCount == 0);
            BEAST_EXPECT(handler.endCount == 0);
        };
        runLocalTest(kMaximumPingMessageSize + 1 - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest((2 * kMaximumPingMessageSize) - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest(
            kMaximumPingMessageSize + 1 - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
        runLocalTest(
            (2 * kMaximumPingMessageSize) - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
    }

    void
    testNormalPingDispatched()
    {
        testcase("normal ping dispatched");

        auto const runLocalTest = [&](std::size_t size, bool compressed = false) {
            auto const buffer = makePingBuffer(size, compressed);
            auto const declared = declaredPingSize(buffer);
            if (BEAST_EXPECT(declared.has_value()))
                BEAST_EXPECT(*declared <= kMaximumPingMessageSize);

            auto handler = TestHandler{};
            handler.compression = compressed;
            auto const [bytes, ec] = invoke(buffer, handler);

            BEAST_EXPECT(!ec);
            BEAST_EXPECT(bytes == buffer.size());
            BEAST_EXPECT(handler.beginCount == 1);
            BEAST_EXPECT(handler.messageCount == 1);
            BEAST_EXPECT(handler.endCount == 1);
        };
        runLocalTest(0);
        runLocalTest(0, true);
    }

    void
    testPingWithSmallUnknownFieldDispatched()
    {
        testcase("ping with small unknown field still dispatched");

        auto const runLocalTest = [&](std::size_t size, bool compressed = false) {
            auto const buffer = makePingBuffer(size, compressed);
            auto const declared = declaredPingSize(buffer);
            if (BEAST_EXPECT(declared.has_value()))
                BEAST_EXPECT(*declared <= kMaximumPingMessageSize);

            auto handler = TestHandler{};
            handler.compression = compressed;
            auto const [bytes, ec] = invoke(buffer, handler);

            BEAST_EXPECT(!ec);
            BEAST_EXPECT(bytes == buffer.size());
            BEAST_EXPECT(handler.beginCount == 1);
            BEAST_EXPECT(handler.messageCount == 1);
            BEAST_EXPECT(handler.endCount == 1);
        };
        // Well under the cap, one byte under it, and exactly at it.
        runLocalTest((kMaximumPingMessageSize / 2) - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest(kMaximumPingMessageSize - 1 - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest(kMaximumPingMessageSize - kMinimumPingSizeWithEmptyUnknownField);
        runLocalTest(
            (kMaximumPingMessageSize / 2) - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
        runLocalTest(
            kMaximumPingMessageSize - 1 - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
        runLocalTest(
            kMaximumPingMessageSize - kMinimumPingSizeCompressedWithEmptyUnknownField, true);
    }

    void
    testManifestsReceiveBound()
    {
        testcase("TMManifests above 32 MiB is dropped before dispatch");

        // A TMManifests with one entry. The entry's tag and length and those of its stobject
        // take 10 bytes of the payload when the stobject is over 2 MiB.
        auto const makeManifestsBuffer = [](std::size_t payloadBytes,
                                            compression::Compressed compressed =
                                                compression::Compressed::Off) {
            protocol::TMManifests manifests;
            manifests.add_list()->set_stobject(std::string(payloadBytes - 10, 'x'));
            auto m = Message{manifests, protocol::mtMANIFESTS};
            return m.getBuffer(compressed);
        };
        constexpr std::size_t kBound = 33'554'432;

        // A payload of exactly the bound is dispatched.
        {
            auto const buffer = makeManifestsBuffer(kBound);
            BEAST_EXPECTS(
                buffer.size() == compression::kHeaderBytes + kBound, std::to_string(buffer.size()));
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECT(!ec);
            BEAST_EXPECT(bytes == buffer.size());
            BEAST_EXPECT(handler.messageCount == 1);
        }

        // One byte more: the bytes are consumed with no error and no dispatch.
        {
            auto const buffer = makeManifestsBuffer(kBound + 1);
            BEAST_EXPECTS(
                buffer.size() == compression::kHeaderBytes + kBound + 1,
                std::to_string(buffer.size()));
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECT(!ec);
            BEAST_EXPECT(bytes == buffer.size());
            BEAST_EXPECT(handler.beginCount == 0);
            BEAST_EXPECT(handler.messageCount == 0);
            BEAST_EXPECT(handler.endCount == 0);
        }

        // The same payload compressed to fewer bytes than the bound: the size it has when it
        // is not compressed is over the bound, so it is dropped in the same way.
        {
            auto const buffer = makeManifestsBuffer(kBound + 1, compression::Compressed::On);
            BEAST_EXPECTS(buffer.size() < kBound, std::to_string(buffer.size()));
            auto handler = TestHandler{};
            handler.compression = true;
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECT(!ec);
            BEAST_EXPECT(bytes == buffer.size());
            BEAST_EXPECT(handler.beginCount == 0);
            BEAST_EXPECT(handler.messageCount == 0);
            BEAST_EXPECT(handler.endCount == 0);
        }
    }

    void
    testEachTypeDispatched()
    {
        testcase("a message of each type is dispatched as that type");

        auto const expectDispatched =
            [this](::google::protobuf::Message const& message, protocol::MessageType type) {
                std::string const name{message.GetTypeName()};
                auto m = Message{message, type};
                auto const buffer = m.getBuffer(compression::Compressed::Off);
                auto handler = TestHandler{};
                handler.inCluster = true;
                auto const [bytes, ec] = invoke(buffer, handler);
                BEAST_EXPECTS(!ec, name + ": " + ec.message());
                BEAST_EXPECTS(bytes == buffer.size(), name);
                BEAST_EXPECTS(handler.lastType == type, name);
                BEAST_EXPECTS(handler.messageCount == 1, name);
                BEAST_EXPECTS(handler.lastMessage == name, name + ": " + handler.lastMessage);
                BEAST_EXPECTS(handler.endCount == 1, name);
                BEAST_EXPECTS(handler.unknownCount == 0, name);
            };
        std::string const hash(32, 'h');

        {
            protocol::TMCluster m;
            auto* node = m.add_clusternodes();
            node->set_publickey("key");
            node->set_reporttime(1);
            node->set_nodeload(1);
            expectDispatched(m, protocol::mtCLUSTER);
        }
        {
            protocol::TMEndpoints m;
            m.set_version(2);
            expectDispatched(m, protocol::mtENDPOINTS);
        }
        {
            protocol::TMTransaction m;
            m.set_rawtransaction("tx");
            m.set_status(protocol::tsNEW);
            expectDispatched(m, protocol::mtTRANSACTION);
        }
        {
            protocol::TMGetLedger m;
            m.set_itype(protocol::liBASE);
            expectDispatched(m, protocol::mtGET_LEDGER);
        }
        {
            protocol::TMLedgerData m;
            m.set_ledgerhash(hash);
            m.set_ledgerseq(1);
            m.set_type(protocol::liBASE);
            expectDispatched(m, protocol::mtLEDGER_DATA);
        }
        {
            protocol::TMProposeSet m;
            m.set_proposeseq(0);
            m.set_currenttxhash(hash);
            m.set_nodepubkey("key");
            m.set_closetime(1);
            m.set_signature("signature");
            m.set_previousledger(hash);
            expectDispatched(m, protocol::mtPROPOSE_LEDGER);
        }
        {
            protocol::TMStatusChange m;
            m.set_ledgerseq(1);
            expectDispatched(m, protocol::mtSTATUS_CHANGE);
        }
        {
            protocol::TMHaveTransactionSet m;
            m.set_status(protocol::tsHAVE);
            m.set_hash(hash);
            expectDispatched(m, protocol::mtHAVE_SET);
        }
        {
            protocol::TMValidation m;
            m.set_validation("validation");
            expectDispatched(m, protocol::mtVALIDATION);
        }
        {
            protocol::TMValidatorListCollection m;
            m.set_version(2);
            m.set_manifest("manifest");
            expectDispatched(m, protocol::mtVALIDATOR_LIST_COLLECTION);
        }
        {
            protocol::TMGetObjectByHash m;
            m.set_type(protocol::TMGetObjectByHash::otLEDGER);
            m.set_query(true);
            expectDispatched(m, protocol::mtGET_OBJECTS);
        }
        {
            protocol::TMHaveTransactions m;
            m.add_hashes(hash);
            expectDispatched(m, protocol::mtHAVE_TRANSACTIONS);
        }
        {
            protocol::TMTransactions m;
            auto* tx = m.add_transactions();
            tx->set_rawtransaction("tx");
            tx->set_status(protocol::tsNEW);
            expectDispatched(m, protocol::mtTRANSACTIONS);
        }
        {
            protocol::TMSquelch m;
            m.set_squelch(true);
            m.set_validatorpubkey("key");
            expectDispatched(m, protocol::mtSQUELCH);
        }
        {
            protocol::TMProofPathRequest m;
            m.set_key(hash);
            m.set_ledgerhash(hash);
            m.set_type(protocol::lmTRANSACTION);
            expectDispatched(m, protocol::mtPROOF_PATH_REQ);
        }
        {
            protocol::TMProofPathResponse m;
            m.set_key(hash);
            m.set_ledgerhash(hash);
            m.set_type(protocol::lmTRANSACTION);
            expectDispatched(m, protocol::mtPROOF_PATH_RESPONSE);
        }
        {
            protocol::TMReplayDeltaRequest m;
            m.set_ledgerhash(hash);
            expectDispatched(m, protocol::mtREPLAY_DELTA_REQ);
        }
        {
            protocol::TMReplayDeltaResponse m;
            m.set_ledgerhash(hash);
            expectDispatched(m, protocol::mtREPLAY_DELTA_RESPONSE);
        }
    }

    void
    testNotDispatched()
    {
        testcase("bytes that are no whole message of a known type");

        // No bytes, and fewer bytes than a header: nothing is consumed, and there is no error.
        for (std::size_t const size : {0uz, compression::kHeaderBytes - 1})
        {
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(std::vector<std::uint8_t>(size), handler);
            BEAST_EXPECTS(!ec, ec.message());
            BEAST_EXPECTS(bytes == 0, std::to_string(bytes));
            BEAST_EXPECT(handler.beginCount == 0);
        }

        // A status change without its last byte: nothing is consumed, and there is no error.
        {
            protocol::TMStatusChange status;
            status.set_ledgerseq(7);
            auto m = Message{status, protocol::mtSTATUS_CHANGE};
            auto buffer = m.getBuffer(compression::Compressed::Off);
            buffer.pop_back();
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECTS(!ec, ec.message());
            BEAST_EXPECTS(bytes == 0, std::to_string(bytes));
            BEAST_EXPECT(handler.beginCount == 0);
        }

        // A compressed message for a handler that did not ask for compression.
        {
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(makePingBuffer(0, true), handler);
            BEAST_EXPECTS(ec == make_error_code(boost::system::errc::protocol_error), ec.message());
            BEAST_EXPECTS(bytes == 0, std::to_string(bytes));
            BEAST_EXPECT(handler.beginCount == 0);
        }

        // A compressed header of a status change that gives a size of over 64 MiB for the
        // message when it is not compressed.
        {
            auto buffer = makePingBuffer(0, true);
            buffer[5] = protocol::mtSTATUS_CHANGE;
            buffer[6] = 0x04;
            buffer[7] = 0x00;
            buffer[8] = 0x00;
            buffer[9] = 0x01;
            auto handler = TestHandler{};
            handler.compression = true;
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECTS(ec == make_error_code(boost::system::errc::message_size), ec.message());
            BEAST_EXPECTS(bytes == 0, std::to_string(bytes));
            BEAST_EXPECT(handler.beginCount == 0);
        }

        // A payload that is no ping: the bytes are consumed, and the message is bad.
        {
            auto buffer = makePingBuffer(0);
            std::fill(buffer.begin() + compression::kHeaderBytes, buffer.end(), std::uint8_t{0});
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECTS(ec == make_error_code(boost::system::errc::bad_message), ec.message());
            BEAST_EXPECTS(bytes == buffer.size(), std::to_string(bytes));
            BEAST_EXPECT(handler.messageCount == 0);
        }

        // A type that no message has: the handler is told, and the bytes are consumed.
        {
            auto buffer = makePingBuffer(0);
            buffer[4] = 0x00;
            buffer[5] = 0x04;
            auto handler = TestHandler{};
            auto const [bytes, ec] = invoke(buffer, handler);
            BEAST_EXPECTS(!ec, ec.message());
            BEAST_EXPECTS(bytes == buffer.size(), std::to_string(bytes));
            BEAST_EXPECTS(handler.unknownCount == 1, std::to_string(handler.unknownCount));
            BEAST_EXPECTS(handler.lastType == 4, std::to_string(handler.lastType));
            BEAST_EXPECT(handler.messageCount == 0);
        }
    }

    void
    testPeerReadsPing()
    {
        testcase("a peer takes a ping from its read buffer and answers it");

        jtx::Env env{*this};
        auto const peer = makeCapturePeer(env);

        protocol::TMPing ping;
        ping.set_type(protocol::TMPing::ptPING);
        ping.set_seq(7);
        auto const wire = Message{ping, protocol::mtPING}.getBuffer(compression::Compressed::Off);

        // The buffer type and the handler type that PeerImp::onReadMessage gives.
        boost::beast::multi_buffer buffer;
        buffer.commit(
            boost::asio::buffer_copy(buffer.prepare(wire.size()), boost::asio::buffer(wire)));
        PeerImp& handler = *peer;
        auto const [bytes, ec] = invokeProtocolMessage(buffer.data(), handler);

        BEAST_EXPECTS(!ec, ec.message());
        BEAST_EXPECTS(bytes == wire.size(), std::to_string(bytes));
        // The answer to a ping is one message, and a ping costs this charge.
        BEAST_EXPECTS(peer->sent().size() == 1, std::to_string(peer->sent().size()));
        BEAST_EXPECTS(
            peer->charges() == std::vector{resource::kFeeModerateBurdenPeer},
            chargesText(peer->charges()));
    }

    void
    testPeerReadsUnknownType()
    {
        testcase("a peer consumes a message of a type that no message has");

        jtx::Env env{*this};
        auto const peer = makeCapturePeer(env);

        auto wire = makePingBuffer(0);
        wire[4] = 0x00;
        wire[5] = 0x04;

        boost::beast::multi_buffer buffer;
        buffer.commit(
            boost::asio::buffer_copy(buffer.prepare(wire.size()), boost::asio::buffer(wire)));
        PeerImp& handler = *peer;
        auto const [bytes, ec] = invokeProtocolMessage(buffer.data(), handler);

        BEAST_EXPECTS(!ec, ec.message());
        BEAST_EXPECTS(bytes == wire.size(), std::to_string(bytes));
        // The peer gives no answer and is charged for useless data.
        BEAST_EXPECTS(peer->sent().empty(), std::to_string(peer->sent().size()));
        BEAST_EXPECTS(
            peer->charges() == std::vector{resource::kFeeUselessData},
            chargesText(peer->charges()));
    }

    void
    run() override
    {
        testEachTypeDispatched();
        testNotDispatched();
        testManifestsReceiveBound();
        testOversizedPingRejected();
        testOversizedPingRejectedFromHeaderAlone();
        testNormalPingDispatched();
        testPingWithSmallUnknownFieldDispatched();
        testPeerReadsPing();
        testPeerReadsUnknownType();
    }
};

BEAST_DEFINE_TESTSUITE(ProtocolMessage, overlay, xrpl);

}  // namespace xrpl::test
