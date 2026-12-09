#pragma once

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/detail/TrafficCount.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/PublicKey.h>
#include <xrpl/server/Manifest.h>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace xrpl {

constexpr std::size_t kMaximumMessageSize = megabytes(64);
// Ping messages should be much smaller than the maximum message size,
// so we define a separate limit for them.
constexpr std::size_t kMaximumPingMessageSize = kilobytes(1);

// Allowance for protobuf framing around each manifest in a TMManifests message.
constexpr std::size_t kManifestFramingBytes = 8;

/**
 * Upper bound on the wire size of a TMManifests message.
 *
 * Allows both counts' worth of entries at @ref maxManifestBytes each, plus
 * framing per entry. Messages larger than this are dropped before parsing,
 * which bounds the work an oversized message can cause.
 *
 * @param enabled The algorithms a key of a manifest can have.
 *
 * @param trustedCount Trusted manifests per message.
 *
 * @param untrustedCount Untrusted manifests per message.
 *
 * @note A node that raises either count accepts larger messages than a peer
 *     running the defaults, and the messages it sends may be dropped by such a
 *     peer. Lowering either count below what peers send drops their manifest
 *     messages, including any trusted key rotations they carry, and the drop
 *     is not recorded on either side.
 */
constexpr std::size_t
maximumManifestsMessageSize(
    EnabledAlgorithms const enabled,
    std::size_t const trustedCount,
    std::size_t const untrustedCount)
{
    return (trustedCount + untrustedCount) * (maxManifestBytes(enabled) + kManifestFramingBytes);
}

// The message size the defaults imply must stay within the overall protocol
// message limit. The same check for the largest configurable counts lives in
// OverlayImpl.h, where the configured bound is visible.
static_assert(
    maximumManifestsMessageSize(
        EnabledAlgorithms::compiled(),
        kMaxTrustedCount,
        kMaxUntrustedCount) < kMaximumMessageSize);

// packaging of messages into length/type-prepended buffers
// ready for transmission.
//
// Message implements simple "packing" of protocol buffers Messages into
// a string prepended by a header specifying the message length.

class Message : public std::enable_shared_from_this<Message>
{
    using Compressed = compression::Compressed;
    using Algorithm = compression::Algorithm;

public:
    /**
     * Builds a message that is counted under the traffic category of its type
     * each time it is sent. A payload too large to frame is not serialized
     * (see oversized()).
     *
     * @param message Protocol message to serialize
     * @param type Protocol message type
     * @param validator Public key of the source validator for a validation or
     *     proposal. It is used to check whether the message should be
     *     squelched.
     */
    Message(
        ::google::protobuf::Message const& message,
        protocol::MessageType type,
        std::optional<PublicKey> const& validator = {});

    /**
     * Builds a message that is counted under the given traffic category each
     * time it is sent, rather than under the category of its type.
     *
     * @param message Protocol message to serialize
     * @param type Protocol message type
     * @param validator Public key of the source validator for a validation or
     *     proposal. It is used to check whether the message should be
     *     squelched.
     * @param category Traffic category the message counts under each time it
     *     is sent
     */
    Message(
        ::google::protobuf::Message const& message,
        protocol::MessageType type,
        std::optional<PublicKey> const& validator,
        TrafficCount::Category category);

    /**
     * Retrieve the size of the packed but uncompressed message data.
     */
    [[nodiscard]] std::size_t
    getBufferSize() const;

    /**
     * Whether the payload is too large for a frame header, so the message was
     * not serialized and its buffer is empty.
     */
    [[nodiscard]] bool
    oversized() const
    {
        return oversized_;
    }

    static std::size_t
    messageSize(::google::protobuf::Message const& message);

    static std::size_t
    totalSize(::google::protobuf::Message const& message);

    /**
     * Retrieve the packed message data. If compressed message is requested but
     * the message is not compressible then the uncompressed buffer is returned.
     * @param tryCompressed Request compressed (Compressed::On) or
     *     uncompressed (Compressed::Off) payload buffer
     * @return Payload buffer
     */
    std::vector<uint8_t> const&
    getBuffer(Compressed tryCompressed);

    /**
     * Get the traffic category
     */
    std::size_t
    getCategory() const
    {
        return category_;
    }

    /**
     * Get the validator's key
     */
    std::optional<PublicKey> const&
    getValidatorKey() const
    {
        return validatorKey_;
    }

private:
    std::vector<uint8_t> buffer_;
    std::vector<uint8_t> bufferCompressed_;
    std::size_t category_;
    std::once_flag onceFlag_;
    std::optional<PublicKey> validatorKey_;

    // Whether the payload was too large to frame, so buffer_ was left empty.
    bool oversized_{};

    /**
     * Set the payload header
     * @param in Pointer to the payload
     * @param payloadBytes Size of the payload excluding the header size
     * @param type Protocol message type
     * @param compression Compression algorithm used in compression,
     *   currently LZ4 only. If None then the message is uncompressed.
     * @param uncompressedBytes Size of the uncompressed message
     */
    static void
    setHeader(
        std::uint8_t* in,
        std::uint32_t payloadBytes,
        int type,
        Algorithm compression,
        std::uint32_t uncompressedBytes);

    /**
     * Try to compress the payload.
     * Can be called concurrently by multiple peers but is compressed once.
     * If the message is not compressible then the serialized buffer_ is used.
     */
    void
    compress();

    /**
     * Get the message type from the payload header.
     * First four bytes are the compression/algorithm flag and the payload size.
     * Next two bytes are the message type
     * @param in Payload header pointer
     * @return Message type
     */
    static int
    getType(std::uint8_t const* in);
};

}  // namespace xrpl
