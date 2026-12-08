#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/PQRatchet.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/beast/unit_test/suite.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/protocol/jss.h>

#include <boost/asio/buffer.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>

#include <xrpl.pb.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace xrpl::test {

class PQRatchet_test : public beast::unit_test::Suite
{
    using Clock = PQRatchet::Clock;
    using Bytes = std::vector<std::uint8_t>;

    static SymmetricKey
    epochZeroKey()
    {
        SymmetricKey key{};
        key.fill(0x5a);
        return key;
    }

    static Bytes
    pingBytes(std::uint32_t seq)
    {
        protocol::TMPing ping;
        ping.set_type(protocol::TMPing::ptPING);
        ping.set_seq(seq);
        Message message{ping, protocol::mtPING};
        return message.getBuffer(compression::Compressed::Off);
    }

    /**
     * One end of a link: its ratchet, the bytes it has received and not read, and the pings it
     * read. A TMPQRatchet it reads goes to its ratchet at once, as PeerImp handles it.
     */
    struct End
    {
        PQRatchet ratchet;
        Clock::time_point now;
        Bytes* toPeer = nullptr;
        Bytes received;
        std::vector<std::uint32_t> pings;
        std::optional<std::string> error;

        End(PQRatchet::Side side, Clock::time_point start)
            : ratchet(side, epochZeroKey(), start), now(start)
        {
        }

        PQRatchet::Sender
        sender()
        {
            return [this](protocol::TMPQRatchet const& m) {
                Message message{m, protocol::mtPQ_RATCHET};
                sendBytes(message.getBuffer(compression::Compressed::Off));
            };
        }

        void
        sendBytes(Bytes const& message)
        {
            auto const record = ratchet.seal(makeSlice(message));
            toPeer->insert(toPeer->end(), record.data(), record.data() + record.size());
        }

        void
        sendPing(std::uint32_t seq)
        {
            sendBytes(pingBytes(seq));
        }

        /**
         * Reads every complete record; the error of the first that fails, if any.
         */
        boost::system::error_code
        read()
        {
            for (;;)
            {
                std::array<boost::asio::const_buffer, 1> const buffers{
                    boost::asio::buffer(received)};
                std::size_t hint = 0;
                auto const [consumed, ec] = invokeSealedMessage(ratchet, buffers, *this, hint);
                if (ec)
                    return ec;
                if (error)
                {
                    return boost::system::errc::make_error_code(
                        boost::system::errc::protocol_error);
                }
                if (consumed == 0)
                    return {};
                received.erase(received.begin(), received.begin() + consumed);
            }
        }

        // The handler interface of invokeProtocolMessage.
        [[nodiscard]] static bool
        compressionEnabled()
        {
            return false;
        }

        [[nodiscard]] static std::size_t
        maxManifestsMessageSize()
        {
            return std::numeric_limits<std::size_t>::max();
        }

        void
        onMessageUnknown(std::uint16_t)
        {
        }

        void
        onMessageBegin(
            std::uint16_t,
            std::shared_ptr<::google::protobuf::Message> const&,
            std::size_t,
            std::size_t,
            bool)
        {
        }

        template <class T>
        void
        onMessage(std::shared_ptr<T> const&)
        {
        }

        void
        onMessage(std::shared_ptr<protocol::TMPing> const& m)
        {
            pings.push_back(m->seq());
        }

        void
        onMessage(std::shared_ptr<protocol::TMPQRatchet> const& m)
        {
            error = ratchet.onRatchet(*m, now, sender());
        }

        void
        onMessageEnd(std::uint16_t, std::shared_ptr<::google::protobuf::Message> const&)
        {
        }
    };

    /**
     * An outbound end and an inbound end joined to each other.
     */
    struct Link
    {
        Clock::time_point start = Clock::now();
        End out{PQRatchet::Side::Outbound, start};
        End in{PQRatchet::Side::Inbound, start};

        Link()
        {
            out.toPeer = &in.received;
            in.toPeer = &out.received;
        }
    };

    static protocol::TMPQRatchet
    keyMessage()
    {
        auto const pair = MLKEMKeyPair::generate(MLKEMVariant::MLKEM768);
        auto const key = pair.encapsulationKey();
        protocol::TMPQRatchet m;
        m.set_key(key.data(), key.size());
        return m;
    }

    static PQRatchet::Sender
    countingSender(int& count)
    {
        return [&count](protocol::TMPQRatchet const&) { ++count; };
    }

    /**
     * Runs one ratchet with messages queued on both ends before each switch.
     */
    void
    ratchetOnce(Link& link, Clock::time_point now, std::uint32_t seq)
    {
        link.out.now = now;
        link.in.now = now;

        // 1. key, then two more records under e from the outbound end; the inbound end has
        // two records under e on their way too.
        BEAST_EXPECT(!link.out.ratchet.onTimer(now, link.out.sender()));
        link.out.sendPing(seq);
        link.out.sendPing(seq + 1);
        link.in.sendPing(seq + 2);
        link.in.sendPing(seq + 3);

        // 2. The inbound end reads key and its two followers, sends ciphertext under e, and
        // then two records under e+1.
        BEAST_EXPECT(!link.in.read());
        link.in.sendPing(seq + 4);
        link.in.sendPing(seq + 5);

        // 3. The outbound end reads two records under e, ciphertext, and two under e+1; it
        // sends done under e, then a record under e+1.
        BEAST_EXPECT(!link.out.read());
        link.out.sendPing(seq + 6);

        // 4. The inbound end reads done, then the record under e+1.
        BEAST_EXPECT(!link.in.read());
    }

    void
    testInOrder()
    {
        testcase("Records open in order");
        Link link;
        for (std::uint32_t seq : {1, 2, 3})
            link.out.sendPing(seq);
        BEAST_EXPECT(!link.in.read());
        BEAST_EXPECT((link.in.pings == std::vector<std::uint32_t>{1, 2, 3}));
        BEAST_EXPECT(link.in.received.empty());
    }

    void
    testRefusedRecords()
    {
        testcase("Out of order, changed and plaintext records refused");
        using boost::system::errc::bad_message;
        {
            Link link;
            link.out.sendPing(1);
            auto const first = link.in.received;
            link.in.received.clear();
            link.out.sendPing(2);
            link.in.received.insert(link.in.received.end(), first.begin(), first.end());
            BEAST_EXPECT(link.in.read() == bad_message);
            BEAST_EXPECT(link.in.pings.empty());
        }
        {
            Link link;
            link.out.sendPing(1);
            link.in.received[PQRatchet::kLengthBytes + 2] ^= 0x01;
            BEAST_EXPECT(link.in.read() == bad_message);
            BEAST_EXPECT(link.in.pings.empty());
        }
        {
            Link link;
            link.in.received = pingBytes(1);
            BEAST_EXPECT(link.in.read());
            BEAST_EXPECT(link.in.pings.empty());
        }
    }

    void
    testOneMessagePerRecord()
    {
        testcase("A record with two messages or part of one closes the link");
        using boost::system::errc::protocol_error;
        {
            Link link;
            auto two = pingBytes(1);
            auto const second = pingBytes(2);
            two.insert(two.end(), second.begin(), second.end());
            link.out.sendBytes(two);
            BEAST_EXPECT(link.in.read() == protocol_error);
            BEAST_EXPECT(link.in.pings.empty());
        }
        {
            Link link;
            auto const whole = pingBytes(1);
            link.out.sendBytes(Bytes(whole.begin(), whole.begin() + 8));
            BEAST_EXPECT(link.in.read() == protocol_error);
            BEAST_EXPECT(link.in.pings.empty());
        }
    }

    void
    testFullRatchet()
    {
        testcase("Ratchets with messages queued on both ends");
        Link link;
        ratchetOnce(link, link.start + std::chrono::seconds(301), 100);
        BEAST_EXPECT(link.out.ratchet.epoch() == 1);
        BEAST_EXPECT(link.in.ratchet.epoch() == 1);

        ratchetOnce(link, link.start + std::chrono::seconds(602), 200);
        BEAST_EXPECT(link.out.ratchet.epoch() == 2);
        BEAST_EXPECT(link.in.ratchet.epoch() == 2);

        BEAST_EXPECT((link.in.pings == std::vector<std::uint32_t>{100, 101, 106, 200, 201, 206}));
        BEAST_EXPECT(
            (link.out.pings == std::vector<std::uint32_t>{102, 103, 104, 105, 202, 203, 204, 205}));
        BEAST_EXPECT(link.in.received.empty());
        BEAST_EXPECT(link.out.received.empty());

        auto json = link.out.ratchet.json(link.start + std::chrono::seconds(612));
        BEAST_EXPECT(json[jss::kem].asString() == "ML-KEM-768");
        BEAST_EXPECT(json[jss::epoch].asUInt() == 2);
        BEAST_EXPECT(json[jss::age].asUInt() == 10);
        BEAST_EXPECT(json[jss::sealed_out].asString() != "0");
        BEAST_EXPECT(json[jss::opened_in].asString() != "0");
    }

    void
    testRatchetDue()
    {
        testcase("A ratchet starts after 300 seconds or 10,000 records");
        {
            Link link;
            int sent = 0;
            BEAST_EXPECT(!link.out.ratchet.onTimer(
                link.start + std::chrono::seconds(299), countingSender(sent)));
            BEAST_EXPECT(sent == 0);
            BEAST_EXPECT(!link.out.ratchet.onTimer(
                link.start + std::chrono::seconds(300), countingSender(sent)));
            BEAST_EXPECT(sent == 1);
        }
        {
            Link link;
            auto const gap = link.start + std::chrono::seconds(30);
            for (std::uint32_t seq = 0; seq != 9'999; ++seq)
                (void)link.out.ratchet.seal(makeSlice(pingBytes(seq)));
            int sent = 0;
            BEAST_EXPECT(!link.out.ratchet.onTimer(gap, countingSender(sent)));
            BEAST_EXPECT(sent == 0);
            (void)link.out.ratchet.seal(makeSlice(pingBytes(9'999)));
            // 10,000 records, but sooner than 30 seconds after the epoch began.
            BEAST_EXPECT(!link.out.ratchet.onTimer(
                link.start + std::chrono::seconds(29), countingSender(sent)));
            BEAST_EXPECT(sent == 0);
            BEAST_EXPECT(!link.out.ratchet.onTimer(gap, countingSender(sent)));
            BEAST_EXPECT(sent == 1);
        }
        {
            Link link;
            int sent = 0;
            BEAST_EXPECT(!link.in.ratchet.onTimer(
                link.start + std::chrono::seconds(301), countingSender(sent)));
            BEAST_EXPECT(sent == 0);
        }
    }

    void
    testSecondStartAndTimeout()
    {
        testcase("A second start while pending is refused, and a pending one times out");
        Link link;
        int sent = 0;
        auto const due = link.start + std::chrono::seconds(301);
        BEAST_EXPECT(!link.out.ratchet.onTimer(due, countingSender(sent)));
        BEAST_EXPECT(sent == 1);
        BEAST_EXPECT(
            !link.out.ratchet.onTimer(due + std::chrono::seconds(60), countingSender(sent)));
        BEAST_EXPECT(sent == 1);
        BEAST_EXPECT(
            link.out.ratchet.onTimer(due + std::chrono::seconds(120), countingSender(sent)));
        BEAST_EXPECT(sent == 1);
    }

    void
    testWrongState()
    {
        testcase("Each wrong-state ratchet message closes the link");
        auto const now = Clock::now();
        // Late enough after the epoch began that a `key` is not too soon.
        auto const later = now + std::chrono::seconds(30);
        int sent = 0;
        auto const send = countingSender(sent);

        auto ciphertext = [] {
            protocol::TMPQRatchet m;
            m.set_ciphertext(std::string(1088, 'c'));
            return m;
        };
        auto done = [] {
            protocol::TMPQRatchet m;
            m.set_done(true);
            return m;
        };

        {
            PQRatchet out(PQRatchet::Side::Outbound, epochZeroKey(), now);
            BEAST_EXPECT(out.onRatchet(keyMessage(), now, send));
            BEAST_EXPECT(out.onRatchet(done(), now, send));
            BEAST_EXPECT(out.onRatchet(ciphertext(), now, send));
        }
        {
            PQRatchet in(PQRatchet::Side::Inbound, epochZeroKey(), now);
            BEAST_EXPECT(in.onRatchet(ciphertext(), later, send));
            BEAST_EXPECT(in.onRatchet(done(), later, send));
            BEAST_EXPECT(!in.onRatchet(keyMessage(), later, send));
            BEAST_EXPECT(in.onRatchet(keyMessage(), later, send));
        }
        {
            PQRatchet in(PQRatchet::Side::Inbound, epochZeroKey(), now);
            BEAST_EXPECT(!in.onRatchet(keyMessage(), later, send));
            protocol::TMPQRatchet notDone;
            notDone.set_done(false);
            BEAST_EXPECT(in.onRatchet(notDone, later, send));
            BEAST_EXPECT(in.epoch() == 0);
        }
        {
            PQRatchet in(PQRatchet::Side::Inbound, epochZeroKey(), now);
            BEAST_EXPECT(in.onRatchet(protocol::TMPQRatchet{}, now, send));
            auto two = keyMessage();
            two.set_done(true);
            BEAST_EXPECT(in.onRatchet(two, now, send));
            protocol::TMPQRatchet shortKey;
            shortKey.set_key(std::string(1183, 'k'));
            BEAST_EXPECT(in.onRatchet(shortKey, later, send));
        }
        BEAST_EXPECT(sent == 2);
    }

    void
    testKeyTooSoon()
    {
        testcase("A key sooner than 15 seconds after the last ratchet closes the link");
        {
            // key, done, key within one second of each other.
            Link link;
            ratchetOnce(link, link.start + std::chrono::seconds(301), 100);
            BEAST_EXPECT(link.in.ratchet.epoch() == 1);
            int sent = 0;
            BEAST_EXPECT(link.in.ratchet.onRatchet(
                keyMessage(), link.start + std::chrono::seconds(302), countingSender(sent)));
            BEAST_EXPECT(sent == 0);
        }
        {
            Link link;
            ratchetOnce(link, link.start + std::chrono::seconds(301), 100);
            int sent = 0;
            BEAST_EXPECT(!link.in.ratchet.onRatchet(
                keyMessage(), link.start + std::chrono::seconds(316), countingSender(sent)));
            BEAST_EXPECT(sent == 1);
        }
        {
            // Epoch 0 begins at the handshake.
            Link link;
            int sent = 0;
            BEAST_EXPECT(link.in.ratchet.onRatchet(
                keyMessage(), link.start + std::chrono::seconds(14), countingSender(sent)));
            BEAST_EXPECT(sent == 0);
        }
    }

    void
    testOldKeyGone()
    {
        testcase("A record under the replaced key is refused");
        Link link;
        link.out.sendPing(1);
        auto const firstRecord = link.in.received;
        BEAST_EXPECT(!link.in.read());

        // One ratchet with no record after it, so the next record of epoch 1 has nonce 0, as
        // the first record of epoch 0 had.
        auto const due = link.start + std::chrono::seconds(301);
        link.out.now = due;
        link.in.now = due;
        BEAST_EXPECT(!link.out.ratchet.onTimer(due, link.out.sender()));
        BEAST_EXPECT(!link.in.read());
        BEAST_EXPECT(!link.out.read());
        BEAST_EXPECT(!link.in.read());
        BEAST_EXPECT(link.in.ratchet.epoch() == 1);

        link.in.received = firstRecord;
        BEAST_EXPECT(link.in.read() == boost::system::errc::bad_message);
    }

public:
    void
    run() override
    {
        testInOrder();
        testRefusedRecords();
        testOneMessagePerRecord();
        testFullRatchet();
        testRatchetDue();
        testSecondStartAndTimeout();
        testWrongState();
        testKeyTooSoon();
        testOldKeyGone();
    }
};

BEAST_DEFINE_TESTSUITE(PQRatchet, overlay, xrpl);

}  // namespace xrpl::test
