#include <xrpld/overlay/Message.h>

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/detail/TrafficCount.h>

#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/PublicKey.h>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace xrpl {

Message::Message(
    ::google::protobuf::Message const& message,
    protocol::MessageType type,
    std::optional<PublicKey> const& validator)
    : Message(message, type, validator, TrafficCount::categorize(message, type, false))
{
}

Message::Message(
    ::google::protobuf::Message const& message,
    protocol::MessageType type,
    std::optional<PublicKey> const& validator,
    TrafficCount::Category category)
    : category_(std::to_underlying(category)), validatorKey_(validator)
{
    using namespace xrpl::compression;

    auto const messageBytes = messageSize(message);

    XRPL_ASSERT(messageBytes, "xrpl::Message::Message : non-empty message input");

    // A payload larger than the header can describe is not serialized, and the message is not sent.
    if (messageBytes > kMaxPayloadBytes)
    {
        oversized_ = true;
        return;
    }

    buffer_.resize(kHeaderBytes + messageBytes);

    setHeader(buffer_.data(), messageBytes, type, Algorithm::None, 0);

    if (messageBytes != 0 && !message.SerializeToArray(buffer_.data() + kHeaderBytes, messageBytes))
    {
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::Message::Message : message not serialized");
        // Serialization fails only when the payload does not fit, so the message is not sent.
        buffer_.clear();
        oversized_ = true;
        return;
        // LCOV_EXCL_STOP
    }

    XRPL_ASSERT(
        getBufferSize() == totalSize(message),
        "xrpl::Message::Message : message size matches the buffer");
}

// static
std::size_t
Message::messageSize(::google::protobuf::Message const& message)
{
#if defined(GOOGLE_PROTOBUF_VERSION) && (GOOGLE_PROTOBUF_VERSION >= 3011000)
    return message.ByteSizeLong();
#else
    return message.ByteSize();
#endif
}

// static
std::size_t
Message::totalSize(::google::protobuf::Message const& message)
{
    return messageSize(message) + compression::kHeaderBytes;
}

void
Message::compress()
{
    using namespace xrpl::compression;
    if (oversized())
        return;

    auto const messageBytes = buffer_.size() - kHeaderBytes;

    auto type = getType(buffer_.data());

    bool const compressible = [&] {
        if (messageBytes <= 70)
            return false;

        switch (type)
        {
            case protocol::mtMANIFESTS:
            case protocol::mtENDPOINTS:
            case protocol::mtTRANSACTION:
            case protocol::mtGET_LEDGER:
            case protocol::mtLEDGER_DATA:
            case protocol::mtGET_OBJECTS:
            case protocol::mtVALIDATOR_LIST_COLLECTION:
            case protocol::mtREPLAY_DELTA_RESPONSE:
            case protocol::mtTRANSACTIONS:
                return true;
            case protocol::mtPING:
            case protocol::mtCLUSTER:
            case protocol::mtPROPOSE_LEDGER:
            case protocol::mtSTATUS_CHANGE:
            case protocol::mtHAVE_SET:
            case protocol::mtVALIDATION:
            case protocol::mtPROOF_PATH_REQ:
            case protocol::mtPROOF_PATH_RESPONSE:
            case protocol::mtREPLAY_DELTA_REQ:
            case protocol::mtHAVE_TRANSACTIONS:
            default:
                break;
        }
        return false;
    }();

    if (compressible)
    {
        auto payload = static_cast<void const*>(buffer_.data() + kHeaderBytes);

        auto const compressedSize = xrpl::compression::compress(
            payload,
            messageBytes,
            [&](std::size_t inSize) {  // size of required compressed buffer
                bufferCompressed_.resize(inSize + kHeaderBytesCompressed);
                return (bufferCompressed_.data() + kHeaderBytesCompressed);
            });

        if (compressedSize < (messageBytes - (kHeaderBytesCompressed - kHeaderBytes)))
        {
            // The buffer was sized for the worst case, so release what compression didn't use.
            bufferCompressed_.resize(kHeaderBytesCompressed + compressedSize);
            bufferCompressed_.shrink_to_fit();
            // NOLINTNEXTLINE(readability-suspicious-call-argument)
            setHeader(bufferCompressed_.data(), compressedSize, type, Algorithm::LZ4, messageBytes);
        }
        else
        {
            bufferCompressed_.clear();
            bufferCompressed_.shrink_to_fit();
        }
    }
}

/**
 * Set payload header
 *
 * The header is a variable-sized structure that contains information about
 * the type of the message and the length and encoding of the payload.
 *
 * The first bit determines whether a message is compressed or uncompressed;
 * for compressed messages, the next three bits identify the compression
 * algorithm.
 *
 * All multi-byte values are represented in big endian.
 *
 * For uncompressed messages (6 bytes), numbering bits from left to right:
 *
 *     - The first 6 bits are set to 0.
 *     - The next 26 bits represent the payload size.
 *     - The remaining 16 bits represent the message type.
 *
 * For compressed messages (10 bytes), numbering bits from left to right:
 *
 *     - The first 32 bits, together, represent the compression algorithm
 *       and payload size:
 *         - The first bit is set to 1 to indicate the message is compressed.
 *         - The next 3 bits indicate the compression algorithm.
 *         - The next 2 bits are reserved at this time and set to 0.
 *         - The remaining 26 bits represent the payload size.
 *     - The next 16 bits represent the message type.
 *     - The remaining 32 bits are the uncompressed message size.
 *
 * The maximum size of a message at this time is 64 MB. Messages larger than
 * this will be dropped and the recipient may, at its option, sever the link.
 *
 * @note While nominally a part of the wire protocol, the framing is subject
 *       to change; future versions of the code may negotiate the use of
 *       substantially different framing.
 */
void
Message::setHeader(
    std::uint8_t* in,
    std::uint32_t payloadBytes,
    int type,
    Algorithm compression,
    std::uint32_t uncompressedBytes)
{
    XRPL_ASSERT(
        payloadBytes <= xrpl::compression::kMaxPayloadBytes,
        "xrpl::Message::setHeader : payload fits the header's size field");

    auto h = in;

    auto const pack = [](std::uint8_t*& in, std::uint32_t value) {
        *in++ = static_cast<std::uint8_t>((value >> 24) & 0xFF);
        *in++ = static_cast<std::uint8_t>((value >> 16) & 0xFF);
        *in++ = static_cast<std::uint8_t>((value >> 8) & 0xFF);
        *in++ = static_cast<std::uint8_t>(value & 0xFF);
    };

    // The compression and reserved bits share this field's first byte, so the size is held to the
    // width parseMessageHeader reads back out of it.
    pack(in, payloadBytes & xrpl::compression::kMaxPayloadBytes);

    *in++ = static_cast<std::uint8_t>((type >> 8) & 0xFF);
    *in++ = static_cast<std::uint8_t>(type & 0xFF);

    if (compression != Algorithm::None)
    {
        // A field of its own, so all 32 bits are the size.
        pack(in, uncompressedBytes);
        *h |= static_cast<std::uint8_t>(compression);
    }
}

std::size_t
Message::getBufferSize() const
{
    return buffer_.size();
}

std::vector<uint8_t> const&
Message::getBuffer(Compressed tryCompressed)
{
    if (tryCompressed == Compressed::Off)
        return buffer_;

    std::call_once(onceFlag_, &Message::compress, this);

    if (!bufferCompressed_.empty())
    {
        return bufferCompressed_;
    }

    return buffer_;
}

int
Message::getType(std::uint8_t const* in)
{
    int const type = (static_cast<int>(*(in + 4)) << 8) + *(in + 5);
    return type;
}

}  // namespace xrpl
