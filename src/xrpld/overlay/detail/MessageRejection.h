#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace xrpl {

/**
 * Why a message was dropped before it was parsed.
 */
enum class MessageRejection : std::uint8_t {
    /**
     * Its payload is larger than its type can carry.
     */
    Oversized,
    /**
     * Its payload is larger than this node is configured to accept, but no larger than a peer
     * configured otherwise may send.
     */
    OverConfiguredSize,
    /**
     * It lists more entries in a repeated field than its type can carry.
     */
    TooManyEntries,
    /**
     * It lists an entry smaller than any its type holds.
     */
    EntryTooSmall,
    /**
     * It holds any group, or a field its type does not define or an enum value its enum does not
     * define took it past its allowance: MessageLimitsBase::kMaxUnknownFields, or a nested
     * message's kMaxNestedUnknownFields. Unknown fields, undefined enum values and repeats of
     * singular fields share that one count; the reason names the kind that passed it.
     */
    TooManyUnknownFields,
    /**
     * A repeat of a singular field took it past its allowance, the count it shares with unknown
     * fields and undefined enum values (see TooManyUnknownFields). A peer that serializes a parsed
     * message never repeats one.
     */
    RepeatedSingularField,
    /**
     * Only a peer in this node's cluster may send it, and its sender is not.
     */
    NotFromCluster,
};

/**
 * Why a message's payload was not parsed: empty if it did not decompress or decode, or otherwise
 * the rejection found before parsing it (see MessageLimits), passed to the handler as is.
 */
using ParseFailure = std::optional<MessageRejection>;

/**
 * The sizes of a message dropped before it was parsed.
 */
struct RejectedSize
{
    // The payload bytes received with the header; the traffic counters count these.
    std::size_t received{};
    // The payload size the header declares on the wire.
    std::size_t wire{};
    // The payload size the header declares uncompressed; the wire size for an uncompressed frame.
    std::size_t uncompressed{};
};

}  // namespace xrpl
