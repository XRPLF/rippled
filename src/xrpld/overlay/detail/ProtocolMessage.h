#pragma once

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/detail/MessageLimits.h>
#include <xrpld/overlay/detail/MessageRejection.h>
#include <xrpld/overlay/detail/ZeroCopyStream.h>

#include <xrpl/basics/safe_cast.h>
#include <xrpl/beast/utility/instrumentation.h>

#include <boost/asio/buffer.hpp>
#include <boost/asio/buffers_iterator.hpp>

#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace xrpl {

inline protocol::MessageType
protocolMessageType(protocol::TMGetLedger const&)
{
    return protocol::mtGET_LEDGER;
}

inline protocol::MessageType
protocolMessageType(protocol::TMReplayDeltaRequest const&)
{
    return protocol::mtREPLAY_DELTA_REQ;
}

inline protocol::MessageType
protocolMessageType(protocol::TMProofPathRequest const&)
{
    return protocol::mtPROOF_PATH_REQ;
}

/**
 * Returns the name of a protocol message given its type.
 */
template <class = void>
std::string
protocolMessageName(int type)
{
    switch (type)
    {
        case protocol::mtMANIFESTS:
            return "manifests";
        case protocol::mtPING:
            return "ping";
        case protocol::mtCLUSTER:
            return "cluster";
        case protocol::mtENDPOINTS:
            return "endpoints";
        case protocol::mtTRANSACTION:
            return "tx";
        case protocol::mtGET_LEDGER:
            return "get_ledger";
        case protocol::mtLEDGER_DATA:
            return "ledger_data";
        case protocol::mtPROPOSE_LEDGER:
            return "propose";
        case protocol::mtSTATUS_CHANGE:
            return "status";
        case protocol::mtHAVE_SET:
            return "have_set";
        case protocol::mtVALIDATOR_LIST_COLLECTION:
            return "validator_list_collection";
        case protocol::mtVALIDATION:
            return "validation";
        case protocol::mtGET_OBJECTS:
            return "get_objects";
        case protocol::mtHAVE_TRANSACTIONS:
            return "have_transactions";
        case protocol::mtTRANSACTIONS:
            return "transactions";
        case protocol::mtSQUELCH:
            return "squelch";
        case protocol::mtPROOF_PATH_REQ:
            return "proof_path_request";
        case protocol::mtPROOF_PATH_RESPONSE:
            return "proof_path_response";
        case protocol::mtREPLAY_DELTA_REQ:
            return "replay_delta_request";
        case protocol::mtREPLAY_DELTA_RESPONSE:
            return "replay_delta_response";
        default:
            break;
    }
    return "unknown";
}

namespace detail {

struct MessageHeader
{
    /**
     * The size of the message on the wire.
     *
     * @note This is the sum of sizes of the header and the payload.
     */
    std::uint32_t totalWireSize = 0;

    /**
     * The size of the header associated with this message.
     */
    std::uint32_t headerSize = 0;

    /**
     * The size of the payload on the wire.
     */
    std::uint32_t payloadWireSize = 0;

    /**
     * Uncompressed message size if the message is compressed.
     */
    std::uint32_t uncompressedSize = 0;

    /**
     * The type of the message.
     */
    std::uint16_t messageType = 0;

    /**
     * Indicates which compression algorithm the payload is compressed with.
     * Currently only lz4 is supported. If None then the message is not
     * compressed.
     */
    compression::Algorithm algorithm = compression::Algorithm::None;
};

template <typename BufferSequence>
auto
buffersBegin(BufferSequence const& bufs)
{
    return boost::asio::buffers_iterator<BufferSequence, std::uint8_t>::begin(bufs);
}

template <typename BufferSequence>
auto
buffersEnd(BufferSequence const& bufs)
{
    return boost::asio::buffers_iterator<BufferSequence, std::uint8_t>::end(bufs);
}

/**
 * Parse a message header.
 *
 * @param ec On failure, set to `errc::success` if not enough bytes were
 *           present, or `errc::no_message` if a valid header was not present.
 * @param bufs Sequence of input buffers; can't be empty.
 * @param size Input data size.
 * @return A seated optional if the message header was successfully parsed, or
 *         an unseated optional otherwise (see @p ec).
 */
template <class BufferSequence>
std::optional<MessageHeader>
parseMessageHeader(boost::system::error_code& ec, BufferSequence const& bufs, std::size_t size)
{
    using namespace xrpl::compression;

    MessageHeader hdr;
    auto iter = buffersBegin(bufs);
    XRPL_ASSERT(iter != buffersEnd(bufs), "xrpl::detail::parseMessageHeader : non-empty buffer");

    // Check valid header compressed message:
    // - 4 bits are the compression algorithm, 1st bit is always set to 1
    // - 2 bits are always set to 0
    // - 26 bits are the payload size
    // - 32 bits are the uncompressed data size
    if (*iter & 0x80)
    {
        hdr.headerSize = kHeaderBytesCompressed;

        // not enough bytes to parse the header
        if (size < hdr.headerSize)
        {
            ec = make_error_code(boost::system::errc::success);
            return std::nullopt;
        }

        if (*iter & 0x0C)
        {
            ec = make_error_code(boost::system::errc::protocol_error);
            return std::nullopt;
        }

        hdr.algorithm = static_cast<compression::Algorithm>(*iter & 0xF0);

        if (hdr.algorithm != compression::Algorithm::LZ4)
        {
            ec = make_error_code(boost::system::errc::protocol_error);
            return std::nullopt;
        }

        for (int i = 0; i != 4; ++i)
            hdr.payloadWireSize = (hdr.payloadWireSize << 8) + *iter++;

        // Keep only the 26-bit size field.
        hdr.payloadWireSize &= compression::kMaxPayloadBytes;

        hdr.totalWireSize = hdr.headerSize + hdr.payloadWireSize;

        for (int i = 0; i != 2; ++i)
            hdr.messageType = (hdr.messageType << 8) + *iter++;

        for (int i = 0; i != 4; ++i)
            hdr.uncompressedSize = (hdr.uncompressedSize << 8) + *iter++;

        return hdr;
    }

    // Check valid header uncompressed message:
    // - 6 bits are set to 0
    // - 26 bits are the payload size
    if ((*iter & 0xFC) == 0)
    {
        hdr.headerSize = kHeaderBytes;

        if (size < hdr.headerSize)
        {
            ec = make_error_code(boost::system::errc::success);
            return std::nullopt;
        }

        hdr.algorithm = Algorithm::None;

        for (int i = 0; i != 4; ++i)
            hdr.payloadWireSize = (hdr.payloadWireSize << 8) + *iter++;

        hdr.uncompressedSize = hdr.payloadWireSize;
        hdr.totalWireSize = hdr.headerSize + hdr.payloadWireSize;

        for (int i = 0; i != 2; ++i)
            hdr.messageType = (hdr.messageType << 8) + *iter++;

        return hdr;
    }

    ec = make_error_code(boost::system::errc::no_message);
    return std::nullopt;
}

/**
 * Parses the payload of one message out of @p buffers.
 *
 * @tparam T The protobuf message type the payload is expected to hold.
 * @tparam Buffers A type meeting the requirements of ConstBufferSequence.
 * @param header The header already parsed from the front of @p buffers.
 * @param buffers Sequence positioned at the header; may hold more than this one frame. The caller
 *                must have checked that it holds @p header's whole frame, and must have gated both
 *                declared sizes against kMaximumMessageSize.
 * @return The parsed message, or why it was not parsed.
 */
template <class T, class Buffers>
std::expected<std::shared_ptr<T>, ParseFailure>
parseMessageContent(MessageHeader const& header, Buffers const& buffers)
    requires(std::is_base_of_v<::google::protobuf::Message, T>)
{
    auto m = std::shared_ptr<T>{};

    // The caller checked the whole frame is present, and Skip succeeds when it lands exactly on the
    // end of the sequence.
    auto const skipHeader = [&header](ZeroCopyInputStream<Buffers>& in) {
        if (in.Skip(unsafeCast<int>(header.headerSize)))
            return true;
        // LCOV_EXCL_START
        UNREACHABLE("xrpl::detail::parseMessageContent : frame shorter than the caller checked");
        return false;
        // LCOV_EXCL_STOP
    };

    auto stream = ZeroCopyInputStream<Buffers>{buffers};
    if (!skipHeader(stream))
        return std::unexpected{ParseFailure{}};  // LCOV_EXCL_LINE

    // Its entries and unknown fields are checked before it is parsed (its size, by
    // rejectFromHeader), so a message over a limit, or one the parser would fail, is never built.
    if (header.algorithm != compression::Algorithm::None)
    {
        // make_unique_for_overwrite skips zero-filling this buffer.
        auto const payload =
            std::make_unique_for_overwrite<std::uint8_t[]>(header.uncompressedSize);

        // decompress() either writes every byte of the buffer above, or reports zero, in which
        // case it's never read.
        auto const payloadSize = xrpl::compression::decompress(
            stream,
            header.payloadWireSize,
            payload.get(),
            header.uncompressedSize,
            header.algorithm);

        if (payloadSize == 0)
            return std::unexpected{ParseFailure{}};

        auto in =
            google::protobuf::io::CodedInputStream{payload.get(), unsafeCast<int>(payloadSize)};
        if (auto const checked = MessageLimitsBase::checkLimits<T>(in); !checked)
            return std::unexpected{checked.error()};
        m = std::make_shared<T>();
        if (!m->ParseFromArray(payload.get(), unsafeCast<int>(payloadSize)))
            return std::unexpected{ParseFailure{}};
    }
    else
    {
        // Checked through a stream of its own, so the parse below starts at the payload.
        auto scan = ZeroCopyInputStream<Buffers>{buffers};
        if (!skipHeader(scan))
            return std::unexpected{ParseFailure{}};  // LCOV_EXCL_LINE
        auto in = google::protobuf::io::CodedInputStream{&scan};
        in.PushLimit(unsafeCast<int>(header.payloadWireSize));
        if (auto const checked = MessageLimitsBase::checkLimits<T>(in); !checked)
            return std::unexpected{checked.error()};

        m = std::make_shared<T>();
        if (!m->ParseFromBoundedZeroCopyStream(&stream, unsafeCast<int>(header.payloadWireSize)))
            return std::unexpected{ParseFailure{}};
    }

    m->DiscardUnknownFields();

    return m;
}

/**
 * Whether a message's header alone shows it is to be dropped unparsed: only the cluster may send
 * its type and its sender is not in it, or its payload is larger than its type can carry, or, for
 * a TMManifests, than this node is configured to accept.
 *
 * @tparam T The protobuf message type the header names.
 * @param header The message's header.
 * @param handler The handler, which says whether the sender is in the cluster and how large a
 *        TMManifests may be.
 * @return Why it is to be dropped, or nothing if it is to be parsed.
 */
template <class T, class Handler>
std::optional<MessageRejection>
rejectFromHeader(MessageHeader const& header, Handler const& handler)
    requires(std::is_base_of_v<::google::protobuf::Message, T>)
{
    using Limits = MessageLimits<T>;
    if constexpr (Limits::kFromClusterOnly)
    {
        if (!handler.cluster())
            return MessageRejection::NotFromCluster;
    }

    auto const size{std::max(header.payloadWireSize, header.uncompressedSize)};
    if (size > Limits::kMaxPayloadBytes)
        return MessageRejection::Oversized;

    // A TMManifests is also held to this node's configured count of manifests per message, which a
    // relay configured with larger counts may exceed. The handler's bound is larger than any
    // count gives while QuantumUOV is enabled; before that, a message over the largest count any
    // node may be configured with is oversized.
    if constexpr (std::is_same_v<T, protocol::TMManifests>)
    {
        if (size > handler.maxManifestsMessageSize())
        {
            return size > Limits::kMaxCountedPayloadBytes ? MessageRejection::Oversized
                                                          : MessageRejection::OverConfiguredSize;
        }
    }
    return std::nullopt;
}

/**
 * Calls `known` with the protobuf type a message type names as its template argument, or
 * `unknown` if it names none.
 *
 * @param type The message type.
 * @param known Called as `known.template operator()<T>()`.
 * @param unknown Called with no arguments.
 * @return What the call returns.
 */
template <class Known, class Unknown>
auto
withMessageType(std::uint16_t type, Known&& known, Unknown&& unknown)
{
    switch (type)
    {
        case protocol::mtMANIFESTS:
            return known.template operator()<protocol::TMManifests>();
        case protocol::mtPING:
            return known.template operator()<protocol::TMPing>();
        case protocol::mtCLUSTER:
            return known.template operator()<protocol::TMCluster>();
        case protocol::mtENDPOINTS:
            return known.template operator()<protocol::TMEndpoints>();
        case protocol::mtTRANSACTION:
            return known.template operator()<protocol::TMTransaction>();
        case protocol::mtGET_LEDGER:
            return known.template operator()<protocol::TMGetLedger>();
        case protocol::mtLEDGER_DATA:
            return known.template operator()<protocol::TMLedgerData>();
        case protocol::mtPROPOSE_LEDGER:
            return known.template operator()<protocol::TMProposeSet>();
        case protocol::mtSTATUS_CHANGE:
            return known.template operator()<protocol::TMStatusChange>();
        case protocol::mtHAVE_SET:
            return known.template operator()<protocol::TMHaveTransactionSet>();
        case protocol::mtVALIDATION:
            return known.template operator()<protocol::TMValidation>();
        case protocol::mtVALIDATOR_LIST_COLLECTION:
            return known.template operator()<protocol::TMValidatorListCollection>();
        case protocol::mtGET_OBJECTS:
            return known.template operator()<protocol::TMGetObjectByHash>();
        case protocol::mtHAVE_TRANSACTIONS:
            return known.template operator()<protocol::TMHaveTransactions>();
        case protocol::mtTRANSACTIONS:
            return known.template operator()<protocol::TMTransactions>();
        case protocol::mtSQUELCH:
            return known.template operator()<protocol::TMSquelch>();
        case protocol::mtPROOF_PATH_REQ:
            return known.template operator()<protocol::TMProofPathRequest>();
        case protocol::mtPROOF_PATH_RESPONSE:
            return known.template operator()<protocol::TMProofPathResponse>();
        case protocol::mtREPLAY_DELTA_REQ:
            return known.template operator()<protocol::TMReplayDeltaRequest>();
        case protocol::mtREPLAY_DELTA_RESPONSE:
            return known.template operator()<protocol::TMReplayDeltaResponse>();
        default:
            return unknown();
    }
}

/**
 * Parses one message's payload and passes it to the handler, or, if MessageLimits drops it
 * unparsed, passes the handler why. Its header has passed rejectFromHeader.
 *
 * @tparam T The protobuf message type the header names.
 * @param header The header already parsed from the front of @p buffers.
 * @param buffers Sequence positioned at the header, holding its whole frame.
 * @param handler The handler to call.
 * @return false if the payload did not decompress or decode, true otherwise.
 */
template <class T, class Buffers, class Handler>
bool
invoke(MessageHeader const& header, Buffers const& buffers, Handler& handler)
    requires(std::is_base_of_v<::google::protobuf::Message, T>)
{
    auto const parsed = parseMessageContent<T>(header, buffers);
    if (!parsed)
    {
        if (!parsed.error())
            return false;
        handler.onMessageRejected(
            header.messageType,
            {
                .received = header.payloadWireSize,
                .wire = header.payloadWireSize,
                .uncompressed = header.uncompressedSize,
            },
            *parsed.error());
        return true;
    }
    auto const& m = *parsed;

    using namespace xrpl::compression;
    handler.onMessageBegin(
        header.messageType,
        m,
        header.payloadWireSize,
        header.uncompressedSize,
        header.algorithm != Algorithm::None);
    handler.onMessage(m);
    handler.onMessageEnd(header.messageType, m);

    return true;
}

}  // namespace detail

/**
 * Calls the handler for up to one protocol message in the passed buffers.
 *
 * If there is insufficient data to produce a complete protocol message, zero is returned for the
 * number of bytes consumed.
 *
 * @tparam Buffers A type meeting the requirements of ConstBufferSequence.
 * @tparam Handler A type providing the onMessage* handlers the dispatch below calls.
 * @param buffers The buffers that contain the data received.
 * @param handler The handler that will be used to process the message.
 * @return The number of bytes consumed, or the error code if any. A frame handled from its header
 *         alone is consumed whole, so this can exceed the bytes passed; the caller skips the rest
 *         as it arrives.
 */
template <class Buffers, class Handler>
std::pair<std::size_t, boost::system::error_code>
invokeProtocolMessage(Buffers const& buffers, Handler& handler)
{
    std::pair<std::size_t, boost::system::error_code> result = {0, {}};

    auto const size = boost::asio::buffer_size(buffers);

    if (size == 0)
        return result;

    auto header = detail::parseMessageHeader(result.second, buffers, size);

    // If we can't parse the header then it may be that we don't have enough
    // bytes yet, or because the message was cut off (if error_code is success).
    // Otherwise we failed to match the header's marker (error_code is set to
    // no_message) or the compression algorithm is invalid (error_code is
    // protocol_error) and signal an error.
    if (!header)
        return result;

    // We implement a maximum size for protocol messages. Sending a message
    // whose size exceeds this may result in the connection being dropped. A
    // larger message size may be supported in the future or negotiated as
    // part of a protocol upgrade.
    static_assert(
        kMaximumMessageSize == std::size_t{compression::kMaxPayloadBytes} + 1,
        "the message limit must be the smallest size the header's size field cannot express");

    if (header->payloadWireSize > kMaximumMessageSize ||
        header->uncompressedSize > kMaximumMessageSize)
    {
        result.second = make_error_code(boost::system::errc::message_size);
        return result;
    }

    // We requested uncompressed messages from the peer but received compressed.
    if (!handler.compressionEnabled() && header->algorithm != compression::Algorithm::None)
    {
        result.second = make_error_code(boost::system::errc::protocol_error);
        return result;
    }

    // A compressed frame's inflated size is allocated before its payload is read, so it must be one
    // the format can produce. The factor is 64-bit so the product cannot wrap.
    if (header->algorithm != compression::Algorithm::None &&
        header->uncompressedSize > header->payloadWireSize * compression::kMaxLZ4Expansion)
    {
        result.second = make_error_code(boost::system::errc::message_size);
        return result;
    }

    if (header->messageType == protocol::mtPING &&
        header->uncompressedSize + header->headerSize > kMaximumPingMessageSize)
    {
        result.second = make_error_code(boost::system::errc::message_size);
        return result;
    }

    // A frame whose header shows it is to be dropped, or whose type has no handler, is handled
    // before its payload is buffered. The handler is given only the part of the payload received
    // so far, since the rest may never arrive.
    auto const received{std::min<std::size_t>(header->payloadWireSize, size - header->headerSize)};
    bool const handledFromHeader = detail::withMessageType(
        header->messageType,
        [&]<class T> {
            auto const rejection{detail::rejectFromHeader<T>(*header, handler)};
            if (rejection)
            {
                handler.onMessageRejected(
                    header->messageType,
                    {
                        .received = received,
                        .wire = header->payloadWireSize,
                        .uncompressed = header->uncompressedSize,
                    },
                    *rejection);
            }
            return rejection.has_value();
        },
        [&] {
            // This charges the sender, so a new message type must be gated behind a capability
            // check at every site that sends it, and sent only to peers that announced it.
            handler.onMessageUnknown(header->messageType, received);
            return true;
        });
    if (handledFromHeader)
    {
        result.first = header->totalWireSize;
        return result;
    }

    // We don't have the whole message yet. This isn't an error but we have
    // nothing to do.
    if (header->totalWireSize > size)
        return result;

    bool const success = detail::withMessageType(
        header->messageType,
        [&]<class T> { return detail::invoke<T>(*header, buffers, handler); },
        [] {
            // LCOV_EXCL_START
            UNREACHABLE("xrpl::invokeProtocolMessage : unknown type past its header");
            return false;
            // LCOV_EXCL_STOP
        });

    result.first = header->totalWireSize;

    if (!success)
        result.second = make_error_code(boost::system::errc::bad_message);

    return result;
}

}  // namespace xrpl
