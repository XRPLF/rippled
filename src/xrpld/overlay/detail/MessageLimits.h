#pragma once

#include <xrpld/core/Config.h>
#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/ReduceRelayCommon.h>
#include <xrpld/overlay/detail/MessageRejection.h>
#include <xrpld/overlay/detail/Tuning.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/instrumentation.h>
#include <xrpl/protocol/KeyAlgorithm.h>
#include <xrpl/protocol/Protocol.h>
#include <xrpl/shamap/SHAMap.h>
#include <xrpl/shamap/SHAMapInnerNode.h>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/wire_format_lite.h>

#include <xrpl.pb.h>

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>

namespace xrpl {

/**
 * What one message of type `T` may carry, checked before it is parsed: the size of its payload
 * (`kMaxPayloadBytes`), its capped repeated fields and their smallest entries (`kRepeated`), the
 * unknown fields each nested message may hold (`kMaxNestedUnknownFields`), and whether only the
 * cluster may send it (`kFromClusterOnly`).
 *
 * Every message type that is dispatched must be specialized below, so a new type cannot go
 * unchecked: this template is declared, but not defined. A type whose repeated fields are not
 * capped says why.
 *
 * @tparam T The protobuf message type.
 */
template <class T>
struct MessageLimits;

/**
 * What every message type's limits share: the repeated-field limit type, the
 * constants they derive from, and the check that applies them.
 */
struct MessageLimitsBase
{
    /**
     * The most times a repeated field may appear in one message.
     */
    struct RepeatedField
    {
        std::int32_t field{};
        std::size_t max{};
        /**
         * The fewest bytes each entry may hold, if the field is length-delimited; 0 for any.
         */
        std::size_t minBytes{};
    };

    /**
     * Whether only a peer in this node's cluster may send the message, so it is dropped unparsed
     * from any other.
     */
    static constexpr bool kFromClusterOnly{false};

    /**
     * The most fields a message may hold that its type does not define, undefined enum values and
     * repeats of a singular field counted with them; each message nested in it may hold
     * kMaxNestedUnknownFields. The parser allocates for each unknown field, so empty ones cost far
     * more memory than their size. A later field sent more often than this must go only to peers
     * that announce support for it.
     */
    static constexpr std::size_t kMaxUnknownFields{16};

    /**
     * The most unknown fields each message nested in the type's messages may hold, counted as
     * kMaxUnknownFields is. A type that lists many small nested messages may allow fewer, since
     * the parser keeps the storage of each one's unknown fields.
     *
     * Each occurrence of a nested message field is counted on its own, which bounds what the
     * parser keeps only while every message field in xrpl.proto is repeated: the parser merges the
     * occurrences of a singular one into one message, unknown fields included. A singular message
     * field added later must share one count across its occurrences.
     */
    static constexpr std::size_t kMaxNestedUnknownFields{kMaxUnknownFields};

    /**
     * The deepest messages may nest within one another: the parser's own default.
     */
    static constexpr std::int32_t kMaxNesting{100};

    /**
     * The most fields a message type may define for the scan to tell a singular field's first
     * occurrence from a repeat. A test checks every type in xrpl.proto against it.
     */
    static constexpr std::size_t kMaxFieldsPerType{64};

    /**
     * Room for a message's fixed fields: the length of each, its tag, and
     * fields a later protocol version may add.
     */
    static constexpr std::size_t kSmallMessageBytes{kilobytes(1)};

    /**
     * The most endpoints a TMEndpoints may list, checked before parsing and
     * again by onMessage(TMEndpoints). The number is arbitrary and has no
     * significance for the protocol.
     */
    static constexpr std::size_t kMaxEndpoints{1023};

    /**
     * The most objects a TMGetObjectByHash may hold. A query asks for at most
     * tuning::kHardMaxReplyNodes, and a fetch pack holds at most
     * LedgerMaster::kFetchPackMaxObjects, which PeerImp checks fits.
     */
    static constexpr std::size_t kMaxGetObjectsEntries{2 * tuning::kHardMaxReplyNodes};

    /**
     * The most nodes a proof path holds: one at each depth, from the root to a
     * leaf.
     */
    static constexpr std::size_t kMaxProofPathNodes{SHAMap::kLeafDepth + 1};

    /**
     * The most blobs a TMValidatorListCollection may hold: ValidatorList::kMaxSupportedBlobs,
     * which PeerImp checks matches.
     */
    static constexpr std::size_t kMaxValidatorListBlobs{5};

    /**
     * The fewest bytes a TMReplayDeltaResponse transaction may hold. Each is a transaction map
     * leaf: a transaction and its metadata, each with its length. The fields every transaction
     * carries (TransactionType, Account, Sequence, Fee, SigningPubKey) take 41 bytes, and the
     * fields all metadata carries (TransactionIndex, TransactionResult, AffectedNodes) 11, so 48
     * is below any.
     */
    static constexpr std::size_t kMinReplayDeltaEntryBytes{48};

    /**
     * The fewest bytes a TMManifests entry may hold: its manifest's tag and length, and the
     * smallest manifest that can verify. That is a revocation, which holds only its sequence (4
     * bytes), master public key (33) and master signature, each with its field header, signed with
     * a secp256k1 master key, whose DER signature `ecdsaCanonicality` accepts from 8 bytes. A
     * signer can choose its nonce, so no larger floor holds for every valid manifest, and an older
     * release relays any manifest it accepts.
     */
    static constexpr std::size_t kMinManifestEntryBytes{2 + (1 + 4) + (2 + 33) + (3 + 8)};

    /**
     * Check a serialized message against MessageLimits<T>, without parsing it: the capped
     * repeated fields it lists, the size of their entries, and the unknown fields and repeated
     * singular fields it and every message nested in it hold.
     *
     * @tparam T The protobuf message type.
     * @param in The message's payload, with a limit set at its end: a length-delimited field is
     *         checked against the bytes left before that limit.
     * @return Nothing if the message is within its limits; else why it is rejected, or an empty
     *         ParseFailure at the first bytes the parser would not decode, so the message is
     *         malformed whichever limit it would also break.
     */
    template <class T>
    [[nodiscard]] static std::expected<void, ParseFailure>
    checkLimits(google::protobuf::io::CodedInputStream& in)
    {
        XRPL_ASSERT(
            in.BytesUntilLimit() >= 0,
            "xrpl::MessageLimitsBase::checkLimits : payload has a limit set");
        auto counts = std::array<std::size_t, MessageLimits<T>::kRepeated.size()>{};
        return checkFields<T>(in, *T::descriptor(), counts, 0);
    }

private:
    /**
     * The most bytes the parser reads for a tag or a length. CodedInputStream reads up to 10 and
     * keeps the low 32 bits, so the scan checks how many bytes each read took. A length must also
     * be below 2^31.
     */
    static constexpr std::int32_t kMaxTagOrLengthBytes{5};

    /**
     * Read a tag as the parser does.
     *
     * @param in The payload, positioned at a tag.
     * @return The tag, 0 at the end of the message, or nothing for bytes the parser does not
     *         decode. ReadTag also returns 0 for a zero tag, which is not the end.
     */
    [[nodiscard]] static std::optional<std::uint32_t>
    readTag(google::protobuf::io::CodedInputStream& in)
    {
        auto const start{in.CurrentPosition()};
        auto const tag{in.ReadTag()};
        if (in.CurrentPosition() - start > kMaxTagOrLengthBytes ||
            (tag == 0 && !in.ConsumedEntireMessage()))
            return std::nullopt;
        return tag;
    }

    /**
     * Read a length-delimited field's length as the parser does, and check that the field ends
     * within the bytes `in` has left. PushLimit caps a new limit at the one already set, so a
     * field declared longer than what is left would otherwise be scanned as if it ended there.
     *
     * @param in The payload, positioned at the field's length.
     * @return The length, or nothing if it is longer than kMaxTagOrLengthBytes, does not decode, or
     *         runs past the current limit. It is read in full, so a length of 2^32 or more is not
     *         cut to its low 32 bits.
     */
    [[nodiscard]] static std::optional<std::uint32_t>
    readLength(google::protobuf::io::CodedInputStream& in)
    {
        auto const start{in.CurrentPosition()};
        auto length = std::uint64_t{};
        if (!in.ReadVarint64(&length) || in.CurrentPosition() - start > kMaxTagOrLengthBytes ||
            length > static_cast<std::uint64_t>(in.BytesUntilLimit()))
            return std::nullopt;
        return static_cast<std::uint32_t>(length);
    }

    /**
     * Skip a field that is not a group, as the parser does, reading its length in at most
     * kMaxTagOrLengthBytes.
     *
     * @param in The payload, positioned after the field's tag.
     * @param tag The field's tag.
     * @return Whether the parser would decode the field.
     */
    [[nodiscard]] static bool
    skipField(google::protobuf::io::CodedInputStream& in, std::uint32_t const tag)
    {
        using google::protobuf::internal::WireFormatLite;

        switch (WireFormatLite::GetTagWireType(tag))
        {
            case WireFormatLite::WIRETYPE_VARINT: {
                auto value = std::uint64_t{};
                return in.ReadVarint64(&value);
            }
            case WireFormatLite::WIRETYPE_FIXED64:
                return in.Skip(8);
            case WireFormatLite::WIRETYPE_FIXED32:
                return in.Skip(4);
            case WireFormatLite::WIRETYPE_LENGTH_DELIMITED: {
                auto const length{readLength(in)};
                return length && in.Skip(static_cast<std::int32_t>(*length));
            }
            default:
                return false;
        }
    }

    /**
     * Check the fields of one message of a T, at `depth`, and of the messages nested in it, against
     * MessageLimits<T>: the outermost message's repeated fields against its `kRepeated`, each
     * nested message's unknown fields against its `kMaxNestedUnknownFields`, and each message's
     * repeats of a field it does not repeat against the same allowance as its unknown fields.
     *
     * @tparam T The protobuf type of the outermost message.
     * @param in The payload, positioned at this message's fields.
     * @param type This message's type.
     * @param counts The outermost message's count of each of `kRepeated`.
     * @param depth How deep this message is nested; 0 for the outermost.
     * @return Nothing if the fields are within their limits, else why the message is rejected, or
     *         an empty ParseFailure at the first bytes, at any depth, the parser would not decode.
     */
    template <class T>
    [[nodiscard]] static std::expected<void, ParseFailure>
    checkFields(
        google::protobuf::io::CodedInputStream& in,
        google::protobuf::Descriptor const& type,
        std::span<std::size_t> counts,
        std::int32_t const depth)
    {
        using google::protobuf::FieldDescriptor;
        using google::protobuf::internal::WireFormatLite;

        auto const limits = depth == 0 ? std::span<RepeatedField const>{MessageLimits<T>::kRepeated}
                                       : std::span<RepeatedField const>{};
        auto const maxUnknown =
            depth == 0 ? kMaxUnknownFields : MessageLimits<T>::kMaxNestedUnknownFields;

        auto const malformed{std::unexpected{ParseFailure{}}};
        auto unknown = std::size_t{};
        auto seen = std::bitset<kMaxFieldsPerType>{};

        // Marks `field` seen in this message, and returns whether it already was: true only for a
        // repeat of a singular field. The parser keeps one value of a singular field, so each
        // repeat is counted with the unknown fields. A message's singular fields then cost this
        // scan at most the fields its type defines plus that allowance; its repeated fields, one
        // step per entry.
        auto const markSeen = [&seen](FieldDescriptor const& field) {
            if (field.is_repeated())
                return false;
            auto const index{static_cast<std::size_t>(field.index())};
            if (index >= seen.size())
            {
                // LCOV_EXCL_START
                UNREACHABLE(
                    "xrpl::MessageLimitsBase::checkFields : field index past kMaxFieldsPerType");
                return false;
                // LCOV_EXCL_STOP
            }
            if (seen.test(index))
                return true;
            seen.set(index);
            return false;
        };

        while (true)
        {
            auto const read{readTag(in)};
            if (!read)
                return malformed;
            auto const tag{*read};
            if (tag == 0)
                break;
            auto const number{static_cast<std::int32_t>(WireFormatLite::GetTagFieldNumber(tag))};
            auto const wireType{WireFormatLite::GetTagWireType(tag)};

            // A field the type does not define, or one sent as another wire type, is kept by the
            // parser as unknown. Packed fields are not supported: one carries many values under one
            // tag, which this scan would count once. A test fails if xrpl.proto has one.
            auto const* field{type.FindFieldByNumber(number)};
            bool const known = field != nullptr &&
                wireType ==
                    WireFormatLite::WireTypeForFieldType(
                        static_cast<WireFormatLite::FieldType>(field->type()));
            if (!known)
            {
                // Field 0 does not exist, and a field that does not decode is malformed whichever
                // limit it would also break.
                if (number == 0)
                    return malformed;
                // xrpl.proto defines no group (a test fails if it gains one), so one is rejected
                // unread, however much it holds.
                if (wireType == WireFormatLite::WIRETYPE_START_GROUP)
                    return std::unexpected{MessageRejection::TooManyUnknownFields};
                if (!skipField(in, tag))
                    return malformed;
                if (++unknown > maxUnknown)
                    return std::unexpected{MessageRejection::TooManyUnknownFields};
                continue;
            }

            RepeatedField const* limit{nullptr};
            for (std::size_t i{}; i < limits.size(); ++i)
            {
                if (limits[i].field != number)
                    continue;
                if (++counts[i] > limits[i].max)
                    return std::unexpected{MessageRejection::TooManyEntries};
                limit = &limits[i];
                break;
            }

            // xrpl.proto's enums are closed, so the parser keeps a value its enum does not define
            // as an unknown field, however often the field appears. Such a value is not an
            // occurrence of the field, so it does not mark the field seen.
            if (field->type() == FieldDescriptor::TYPE_ENUM)
            {
                auto value = std::uint64_t{};
                if (!in.ReadVarint64(&value))
                    return malformed;
                bool const defined{
                    field->enum_type()->FindValueByNumber(static_cast<std::int32_t>(value)) !=
                        nullptr,
                };
                if (!defined)
                {
                    ++unknown;
                    if (unknown > maxUnknown)
                        return std::unexpected{MessageRejection::TooManyUnknownFields};
                    continue;
                }
                if (markSeen(*field))
                {
                    ++unknown;
                    if (unknown > maxUnknown)
                        return std::unexpected{MessageRejection::RepeatedSingularField};
                }
                continue;
            }

            // A repeat, or a value that is not length-delimited, is skipped. A repeat is counted
            // only once its value decodes, so bytes the parser would not decode stay malformed.
            // xrpl.proto has no singular message field, which the parser would merge rather than
            // replace; a test fails if it gains one.
            bool const repeat{markSeen(*field)};
            if (repeat || wireType != WireFormatLite::WIRETYPE_LENGTH_DELIMITED)
            {
                if (!skipField(in, tag))
                    return malformed;
                if (repeat)
                {
                    ++unknown;
                    if (unknown > maxUnknown)
                        return std::unexpected{MessageRejection::RepeatedSingularField};
                }
                continue;
            }

            auto const length{readLength(in)};
            if (!length)
                return malformed;
            if (limit != nullptr && *length < limit->minBytes)
                return std::unexpected{MessageRejection::EntryTooSmall};

            if (field->type() != FieldDescriptor::TYPE_MESSAGE)
            {
                if (!in.Skip(static_cast<std::int32_t>(*length)))
                    return malformed;
                continue;
            }

            // Nested deeper than the parser accepts, it is malformed.
            // xrpl.proto nests messages two deep at most.
            if (depth >= kMaxNesting)
                return malformed;  // LCOV_EXCL_LINE
            auto const outer{in.PushLimit(static_cast<std::int32_t>(*length))};
            if (auto const checked = checkFields<T>(in, *field->message_type(), counts, depth + 1);
                !checked)
                return checked;
            in.PopLimit(outer);
        }
        return {};
    }
};

/**
 * Limits for a message of fixed fields only.
 */
struct SmallMessageLimits : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kSmallMessageBytes};
    static constexpr std::array<RepeatedField, 0> kRepeated{};
};

// A ping is also checked against kMaximumPingMessageSize before this.
template <>
struct MessageLimits<protocol::TMPing> : SmallMessageLimits
{
};

// The most manifests any node may be configured to send; a message over this node's configured
// size is also dropped, as OverConfiguredSize. Each manifest listed is at least the smallest one,
// so the size also bounds how many it lists.
template <>
struct MessageLimits<protocol::TMManifests> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes = maximumManifestsMessageSize(
        EnabledAlgorithms::compiled(),
        Config::kMaxManifestCount,
        Config::kMaxManifestCount);
    // A TMManifest holds only its manifest, and the parser would keep up to kMaxUnknownFields
    // more fields' storage for each of the thousands of entries a message can list. No release
    // sends one with unknown fields: each builds the entries it sends or relays. So a field later
    // added to TMManifest must go only to peers that announce support for it.
    static constexpr std::size_t kMaxNestedUnknownFields{0};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMManifests::kListFieldNumber,
            .max = std::numeric_limits<std::size_t>::max(),
            .minBytes = kMinManifestEntryBytes,
        },
    };
};

// Only a peer in this node's cluster may send one, and its peers are trusted by configuration, so
// its lists are not capped: how many load sources it reports follows its own resource manager.
template <>
struct MessageLimits<protocol::TMCluster> : MessageLimitsBase
{
    static constexpr bool kFromClusterOnly{true};
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array<RepeatedField, 0> kRepeated{};
};

template <>
struct MessageLimits<protocol::TMValidatorListCollection> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMValidatorListCollection::kBlobsFieldNumber,
            .max = kMaxValidatorListBlobs,
        },
    };
};

// A ledger's transactions have no protocol-wide cap, so their entries are bounded by size instead:
// none may be smaller than any transaction with its metadata.
template <>
struct MessageLimits<protocol::TMReplayDeltaResponse> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMReplayDeltaResponse::kTransactionFieldNumber,
            .max = std::numeric_limits<std::size_t>::max(),
            .minBytes = kMinReplayDeltaEntryBytes,
        },
    };
};

template <>
struct MessageLimits<protocol::TMStatusChange> : SmallMessageLimits
{
};

template <>
struct MessageLimits<protocol::TMHaveTransactionSet> : SmallMessageLimits
{
};

template <>
struct MessageLimits<protocol::TMSquelch> : SmallMessageLimits
{
};

template <>
struct MessageLimits<protocol::TMProofPathRequest> : SmallMessageLimits
{
};

template <>
struct MessageLimits<protocol::TMReplayDeltaRequest> : SmallMessageLimits
{
};

// A proposal holds the public key and the signature of its signer. The largest key and the largest
// signature of the algorithms of this build do not fit a small message.
template <>
struct MessageLimits<protocol::TMProposeSet> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{
        kSmallMessageBytes + maxPublicKeySize(EnabledAlgorithms::compiled()) +
        maxSignatureSize(EnabledAlgorithms::compiled())};
    static constexpr std::array<RepeatedField, 0> kRepeated{};
};

// One validation; its amendment list is the largest part, a few KB.
template <>
struct MessageLimits<protocol::TMValidation> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kilobytes(64)};
    static constexpr std::array<RepeatedField, 0> kRepeated{};
};

template <>
struct MessageLimits<protocol::TMTransaction> : MessageLimitsBase
{
    // Releases before 3.5.0 accept transactions of up to 1 MiB. One over this release's size is
    // dropped unparsed as useless data, which costs less than failing to parse it.
    static constexpr std::size_t kMaxPayloadBytes{kTxMaxSizeBytes + kSmallMessageBytes};
    static constexpr std::array<RepeatedField, 0> kRepeated{};
};

template <>
struct MessageLimits<protocol::TMEndpoints> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kilobytes(128)};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMEndpoints::kEndpointsV2FieldNumber,
            .max = kMaxEndpoints,
        },
    };
};

template <>
struct MessageLimits<protocol::TMHaveTransactions> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kilobytes(512)};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMHaveTransactions::kHashesFieldNumber,
            .max = reduce_relay::kMaxTxQueueSize,
        },
    };

    static_assert(
        (reduce_relay::kMaxTxQueueSize * (UInt256::kBytes + 2)) < kMaxPayloadBytes,
        "a TMHaveTransactions of the most hashes must fit its limit");
};

template <>
struct MessageLimits<protocol::TMGetLedger> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kilobytes(512)};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMGetLedger::kNodeIDsFieldNumber,
            .max = static_cast<std::size_t>(tuning::kHardMaxReplyNodes),
        },
    };

    // A node ID is its 32-byte id and a byte of depth, plus its tag and length.
    static_assert(
        (tuning::kHardMaxReplyNodes * (UInt256::kBytes + 1 + 2)) + kSmallMessageBytes <
            kMaxPayloadBytes,
        "a TMGetLedger of the most node IDs must fit its limit");
};

template <>
struct MessageLimits<protocol::TMLedgerData> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMLedgerData::kNodesFieldNumber,
            .max = static_cast<std::size_t>(tuning::kHardMaxReplyNodes),
        },
    };
};

template <>
struct MessageLimits<protocol::TMGetObjectByHash> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMGetObjectByHash::kObjectsFieldNumber,
            .max = kMaxGetObjectsEntries,
        },
    };
};

template <>
struct MessageLimits<protocol::TMTransactions> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{kMaximumMessageSize};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMTransactions::kTransactionsFieldNumber,
            .max = reduce_relay::kMaxTxQueueSize,
        },
    };
};

template <>
struct MessageLimits<protocol::TMProofPathResponse> : MessageLimitsBase
{
    static constexpr std::size_t kMaxPayloadBytes{megabytes(4)};
    static constexpr std::array kRepeated{
        RepeatedField{
            .field = protocol::TMProofPathResponse::kPathFieldNumber,
            .max = kMaxProofPathNodes,
        },
    };

    static_assert(
        (kMaxProofPathNodes * ((SHAMapInnerNode::kBranchFactor * UInt256::kBytes) + 8)) +
                (kTxMaxSizeBytes * 2) <
            kMaxPayloadBytes,
        "a proof path to the largest transaction leaf must fit its limit");
};

}  // namespace xrpl
