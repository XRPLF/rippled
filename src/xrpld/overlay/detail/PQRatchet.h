#pragma once

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/ProtocolMessage.h>

#include <xrpl/basics/Buffer.h>
#include <xrpl/basics/Slice.h>
#include <xrpl/crypto/MLKEM.h>
#include <xrpl/json/json_value.h>

#include <boost/asio/buffer.hpp>
#include <boost/beast/core/buffers_suffix.hpp>
#include <boost/system/errc.hpp>
#include <boost/system/error_code.hpp>

#include <openssl/types.h>

#include <xrpl.pb.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace xrpl {

/**
 * The record layer and ML-KEM-768 key ratchet of one peer link, with no socket.
 *
 * Every message after the handshake travels as one record: a 4-byte big-endian length, then
 * the AES-256-GCM sealing of the message's wire bytes with its 16-byte tag. Each direction has
 * its own key and a 96-bit nonce that counts the records of the epoch from 0, so a record out
 * of order fails its tag.
 *
 * Epoch 0 starts from the TLS exporter. The outbound side starts a ratchet; the epoch key
 * K(e+1) is HKDF-SHA256(salt K(e), ikm the ML-KEM-768 shared secret), and each side switches
 * a direction's key right after the last record it sealed or opened under K(e), with no field
 * that names the epoch:
 *   1. outbound sends `key` under e;
 *   2. inbound sends `ciphertext` as its last record under e, then seals under e+1;
 *   3. outbound opens under e+1 from the record after `ciphertext`, sends `done` as its last
 *      record under e, then seals under e+1;
 *   4. inbound opens under e+1 after `done`.
 *
 * Called on the peer's strand, except json(), which any thread may call. A replaced key is
 * erased.
 */
class PQRatchet
{
public:
    using Clock = std::chrono::steady_clock;

    /**
     * Which side of the TCP connection this peer is.
     */
    enum class Side { Outbound, Inbound };

    /**
     * Sends one TMPQRatchet; the call seals it before it returns.
     */
    using Sender = std::function<void(protocol::TMPQRatchet const&)>;

    /**
     * Bytes of the length before each record body.
     */
    static constexpr std::size_t kLengthBytes = 4;

    /**
     * The largest record body: the largest message with a compressed header, and the tag.
     */
    static constexpr std::size_t kMaxRecordBody =
        kMaximumMessageSize + compression::kHeaderBytesCompressed + kAesGcmTagSize;

    /**
     * @param epochKey K0, the epoch 0 key both sides share.
     * @param now the start of epoch 0, for the ratchet interval and json's age.
     */
    PQRatchet(Side side, SymmetricKey const& epochKey, Clock::time_point now);

    /**
     * Epoch 0 of an established TLS session: K0 is the 32 bytes of SSL_export_keying_material
     * with label "EXPORTER-xrpld-pq-ratchet" and no context.
     *
     * @return nullptr when OpenSSL cannot export.
     */
    [[nodiscard]] static std::unique_ptr<PQRatchet>
    fromExporter(SSL* ssl, Side side, Clock::time_point now);

    PQRatchet(PQRatchet const&) = delete;
    PQRatchet&
    operator=(PQRatchet const&) = delete;
    PQRatchet(PQRatchet&&) = delete;
    PQRatchet&
    operator=(PQRatchet&&) = delete;
    ~PQRatchet();

    /**
     * The record for one message's wire bytes, sealed under the current sending key.
     */
    [[nodiscard]] Buffer
    seal(Slice message);

    /**
     * Opens one record body (its bytes after the length) under the current receiving key.
     *
     * @return nullopt when the tag fails: a wrong key, a record out of order, a changed byte or
     *     bytes that were never sealed.
     */
    [[nodiscard]] std::optional<Buffer>
    open(Slice body);

    /**
     * Called at each tick of the peer timer. On the outbound side, starts a ratchet (sends
     * `key`) when none is pending, tuning::kPQRatchetMinGap has passed since the epoch began,
     * and tuning::kPQRatchetMessages records were sealed or tuning::kPQRatchetInterval has
     * passed since the epoch began.
     *
     * @return the reason to close the link when a ratchet had no `ciphertext` by the second
     *     tick after its `key` was sent; nullopt otherwise.
     */
    [[nodiscard]] std::optional<std::string>
    onTimer(Clock::time_point now, Sender const& send);

    /**
     * Handles a TMPQRatchet opened from the link, before the next record is opened.
     *
     * @return the reason to close the link for a message with no field or more than one, a
     *     `key` or `done` at the outbound side, a `ciphertext` at the inbound side, a second
     *     `key` before `done`, a `key` sooner than half of tuning::kPQRatchetMinGap after the
     *     epoch began, a `done` that is false, a `ciphertext` or `done` with no ratchet
     *     pending, or a key or ciphertext ML-KEM-768 refuses; nullopt otherwise.
     */
    [[nodiscard]] std::optional<std::string>
    onRatchet(protocol::TMPQRatchet const& m, Clock::time_point now, Sender const& send);

    /**
     * The number of ratchets this side has finished.
     */
    [[nodiscard]] std::uint64_t
    epoch() const
    {
        return epoch_.load();
    }

    /**
     * {kem, epoch, age (seconds since the epoch began), sealed_out, opened_in (bytes)}.
     */
    [[nodiscard]] json::Value
    json(Clock::time_point now) const;

private:
    struct Direction
    {
        SymmetricKey key{};
        std::uint64_t counter = 0;
    };

    static void
    setKey(Direction& direction, SymmetricKey const& epochKey, bool outboundToInbound);

    void
    setEpochKey(SymmetricKey& next);

    void
    finishEpoch(Clock::time_point now);

    Side const side_;
    SymmetricKey epochKey_{};
    Direction send_;
    Direction receive_;
    // Outbound: the key pair whose `key` was sent, until its `ciphertext` arrives.
    std::optional<MLKEMKeyPair> pendingPair_;
    int pendingTicks_ = 0;
    // Inbound: the receiving key of the next epoch, until `done` arrives.
    std::optional<SymmetricKey> pendingReceive_;
    std::uint64_t sealedThisEpoch_ = 0;

    std::atomic<std::uint64_t> epoch_{0};
    std::atomic<Clock::rep> epochStart_;
    std::atomic<std::uint64_t> sealedOut_{0};
    std::atomic<std::uint64_t> openedIn_{0};
};

/**
 * Reads, opens and dispatches the record at the front of the received bytes: the sealed
 * counterpart of invokeProtocolMessage.
 *
 * The record must hold exactly one complete message, which goes to invokeProtocolMessage, so
 * the handler sees each message once. The caller opens the next record only after this
 * returns, so a TMPQRatchet the handler passes to PQRatchet::onRatchet changes the key of the
 * next record.
 *
 * @param hint set to the number of bytes still missing when the record is incomplete.
 * @return the bytes consumed (0 when the record is incomplete), or message_size for a body
 *     over PQRatchet::kMaxRecordBody or under the tag, bad_message for a failed tag, and
 *     protocol_error for a record that does not hold exactly one complete message.
 */
template <class Buffers, class Handler>
std::pair<std::size_t, boost::system::error_code>
invokeSealedMessage(PQRatchet& ratchet, Buffers const& buffers, Handler& handler, std::size_t& hint)
{
    using boost::system::errc::make_error_code;
    std::pair<std::size_t, boost::system::error_code> result = {0, {}};

    auto const size = boost::asio::buffer_size(buffers);
    if (size < PQRatchet::kLengthBytes)
    {
        hint = PQRatchet::kLengthBytes - size;
        return result;
    }

    std::array<std::uint8_t, PQRatchet::kLengthBytes> length{};
    boost::asio::buffer_copy(boost::asio::buffer(length), buffers);
    std::size_t const body = (std::size_t{length[0]} << 24) | (std::size_t{length[1]} << 16) |
        (std::size_t{length[2]} << 8) | std::size_t{length[3]};
    if (body > PQRatchet::kMaxRecordBody || body < kAesGcmTagSize)
    {
        result.second = make_error_code(boost::system::errc::message_size);
        return result;
    }
    if (size < PQRatchet::kLengthBytes + body)
    {
        hint = PQRatchet::kLengthBytes + body - size;
        return result;
    }

    Buffer sealed(body);
    boost::beast::buffers_suffix<Buffers> rest(buffers);
    rest.consume(PQRatchet::kLengthBytes);
    boost::asio::buffer_copy(boost::asio::buffer(sealed.data(), sealed.size()), rest);

    auto const plaintext = ratchet.open(sealed);
    if (!plaintext)
    {
        result.second = make_error_code(boost::system::errc::bad_message);
        return result;
    }

    std::array<boost::asio::const_buffer, 1> const message{
        boost::asio::const_buffer(plaintext->data(), plaintext->size())};

    // Refuse a record with part of a message or more than one before the handler sees any.
    boost::system::error_code headerError;
    std::optional<detail::MessageHeader> header;
    if (!plaintext->empty())
        header = detail::parseMessageHeader(headerError, message, plaintext->size());
    if (!header || header->totalWireSize != plaintext->size())
    {
        result.second = make_error_code(boost::system::errc::protocol_error);
        return result;
    }

    std::size_t messageHint = 0;
    auto const [consumed, ec] = invokeProtocolMessage(message, handler, messageHint);
    if (ec)
    {
        result.second = ec;
        return result;
    }
    if (consumed != plaintext->size())
    {
        result.second = make_error_code(boost::system::errc::protocol_error);
        return result;
    }

    result.first = PQRatchet::kLengthBytes + body;
    return result;
}

}  // namespace xrpl
