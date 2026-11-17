#pragma once

#include <xrpld/overlay/Compression.h>
#include <xrpld/overlay/Message.h>

#include <xrpl/basics/ByteUtilities.h>
#include <xrpl/shamap/SHAMapInnerNode.h>

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace xrpl::tuning {

/**
 * How many ledgers off a server can be and we will
 * still consider it converged
 */
static constexpr std::uint32_t kConvergedLedgerLimit = 24;

/**
 * How many ledgers off a server has to be before we
 * consider it diverged
 */
static constexpr std::uint32_t kDivergedLedgerLimit = 128;

/**
 * The soft cap on the number of ledger entries in a single reply.
 */
static constexpr auto kSoftMaxReplyNodes = 8192;

/**
 * The hard cap on the number of ledger entries in a single reply.
 */
static constexpr auto kHardMaxReplyNodes = 12288;

/**
 * The cap on the bytes of data in a single TMLedgerData, TMGetObjectByHash or
 * TMTransactions reply, fetch packs aside. A reply stops taking entries once it
 * reaches this, so it exceeds it by at most one entry.
 */
static constexpr std::size_t kSoftMaxReplyBytes{megabytes(8)};

/**
 * The largest TMLedgerData reply passed on for another peer, as parsed. A larger one is not passed
 * on, so it never fills the requester's queue, and its requester is charged as for a full-size
 * reply. Its sender is not charged: one that caps replies by node count, as 3.4.1 does,
 * can honestly build a reply over this size.
 */
static constexpr std::size_t kMaxRelayedReplyBytes{kSoftMaxReplyBytes + megabytes(2)};

// Entry data is most of a reply, so capping it keeps the reply well within the
// largest message a peer accepts.
static_assert(kSoftMaxReplyBytes * 2 < kMaximumMessageSize);

/**
 * How many timer intervals a sendq has to stay large before we disconnect
 */
static constexpr auto kSendqIntervals = 4;

/**
 * How many messages on a send queue before we refuse queries
 */
static constexpr auto kDropSendQueue = 192;

/**
 * How many messages we consider reasonable sustained on a send queue
 */
static constexpr auto kTargetSendQueue = 128;

/**
 * How many bytes on a send queue before we refuse queries and count the queue
 * as large. Send queue bytes count each message's uncompressed size, whether or
 * not it is sent compressed.
 */
static constexpr std::size_t kDropSendQueueBytes{megabytes(32)};

/**
 * How many bytes a send queue may hold before we disconnect.
 */
static constexpr std::size_t kMaxSendQueueBytes{megabytes(128)};

/**
 * How many bytes of reply a request is served before the reply is charged by
 * its size. Typical replies are free, including one to the request an inbound
 * ledger sends after each reply: up to 128 node IDs at depth 1. An object
 * reply's size charge is on top of its per-object charge. A relay pays the size
 * charge for each TMGetLedger request it relays, and charges its origin the
 * same, up to a full-size reply's charge, when it passes the reply back.
 */
static constexpr std::size_t kFreeReplyBytes{megabytes(1)};

/**
 * How many bytes of reply past `kFreeReplyBytes` cost one unit of charge.
 */
static constexpr std::size_t kReplyBytesPerUnit{kilobytes(4)};

/**
 * The least a relayed TMGetLedger request is charged, in units: a tenth of the
 * per-request charge it skips (kFeeModerateBurdenPeer, 250), since any peer can
 * set the cookie.
 */
static constexpr std::size_t kRelayedRequestBaseUnits{25};

/**
 * How many node IDs a relayed TMGetLedger request lists per unit of its minimum
 * charge, on top of `kRelayedRequestBaseUnits`.
 */
static constexpr std::size_t kRelayedNodeIdsPerUnit{256};

/**
 * The most balance requests relayed to one peer, and their replies, may build
 * up at that peer, as its resource manager measures a balance. Each reply still
 * to come counts as a full-size reply (`kSoftMaxReplyBytes`) until it arrives.
 * It is half the balance at which a peer is warned (resource::kWarningThreshold,
 * 5,000), so relaying, which sums the requests of all origins, keeps this node
 * well below being disconnected by that peer. Past it, a request goes to
 * another peer with the data, or is not relayed. A server drops the requests a
 * peer relays to it past the same balance, rather than charging them, so a
 * relay that keeps no such balance is not disconnected either.
 */
static constexpr std::int64_t kMaxRelayedBalance{2'500};

/**
 * The most replies the requests one requester relayed through this node to one
 * peer may be awaiting at once. Each awaited reply holds part of that peer's
 * room under `kMaxRelayedBalance`, so without a share per requester, one
 * requester could hold all of it and leave none for the others.
 */
static constexpr std::size_t kMaxRelayedRepliesPerRequester{10};

/**
 * How long a fetch pack request sent to a peer is awaited. A full pack is far
 * larger than any other reply, so it is given longer to arrive over a slow link
 * than PeerRequests::kTimeout.
 */
static constexpr std::chrono::seconds kFetchPackRequestTimeout{60};

/**
 * How long a ledger data request is awaited: far longer than an honest reply
 * takes.
 */
static constexpr std::chrono::seconds kLedgerDataRequestTimeout{240};

/**
 * The most awaited replies kept per ledger or transaction set per peer. A peer
 * is asked again at most once per reply or timeout, and twice on a tick after
 * unrequested progress.
 */
static constexpr std::uint32_t kMaxAwaitedRepliesPerHash{4};

/**
 * How often to log send queue size
 */
static constexpr auto kSendQueueLogFreq = 64;

/**
 * How often we check for idle peers (seconds)
 */
static constexpr auto kCheckIdlePeers = 4;

/**
 * The maximum number of levels to search
 */
static constexpr auto kMaxQueryDepth = 3;

/**
 * The most transaction set data jobs one peer may have queued or running before
 * more data from it that answers no request is dropped. Replies, which this
 * node's requests bound, are always queued. The limit is per peer, so with many
 * peers their unrequested jobs can still wait ahead of replies.
 */
static constexpr std::int32_t kMaxTxSetDataJobsPerPeer{4};

/**
 * Bytes reserved for each read from the socket.
 */
constexpr std::size_t kReadBufferBytes = kilobytes(16);

/**
 * The largest frame the protocol admits: the maximum declared payload plus the longer header.
 */
constexpr std::size_t kMaxFrameBytes = kMaximumMessageSize + compression::kHeaderBytesCompressed;

// Room for one largest message past the serving limit, so relayed messages, queued only below
// it, never take a queue to the limit at which the peer is failed. For jobs serving this peer,
// which can each pass the busy check, it is a backstop, not a bound.
static_assert(kDropSendQueueBytes + kMaxFrameBytes <= kMaxSendQueueBytes);

/**
 * Ceiling on the read buffer, which holds an incomplete frame until the rest arrives.
 *
 * @note This bounds the buffer's readable size, not its heap. beast does not count a front block's
 *       consumed prefix against its own limit, so the peak allocation exceeds this. Once the read
 *       loop consumes a frame above kReadBufferHighWater or the capacity exceeds that mark, it
 *       rebuilds the buffer fresh at this ceiling, holding only what is still readable, so the
 *       excess does not outlive the frame.
 */
constexpr std::size_t kMaxReadBufferBytes = kMaxFrameBytes + kReadBufferBytes;

/**
 * Floor on the capacity above which the read loop releases the buffer.
 *
 * The release fires when the capacity is above both this and a multiple of what is still readable,
 * or when the read loop has just consumed a frame larger than this, so this is the bound that
 * governs a buffer holding little or nothing. A read's worth on its own would free the one block
 * ordinary traffic reuses, so this leaves room for the blocks beast adds while a frame spans
 * several reads.
 */
constexpr std::size_t kReadBufferHighWater = 4 * kReadBufferBytes;

/**
 * Multiple of the readable size above which the read loop treats the capacity as excess.
 *
 * beast grows the buffer by a factor of two, whose worst case leaves the capacity at about three
 * times the readable size, so a frame spanning many reads is never released mid-delivery.
 */
constexpr std::size_t kReadBufferSlackFactor = 4;

// The most the read loop can hold over is one byte short of the largest frame a header can declare,
// since a frame that long would be complete and consumed.
static_assert(
    kMaxReadBufferBytes >=
        (compression::kMaxPayloadBytes + compression::kHeaderBytesCompressed - 1) +
            kReadBufferBytes,
    "the read buffer ceiling must admit a whole read above the largest incomplete frame");

/**
 * Validation messages shorter than this many bytes are charged as malformed
 * without being parsed. A validation's required fields alone take more bytes.
 * So no valid validation is this short.
 */
constexpr std::size_t kMinValidationBytes = 50;

/**
 * TMGetObjectByHash differential pricing.
 *
 * Honest peers ask for at most 8 hashes per call (the header, or up to
 * 4 state + 4 tx hashes from `InboundLedger::getNeededHashes()`), which the
 * free tier covers. Requests past the free tier are charged per object, a
 * miss more than a hit, with a surcharge by size band. A request that fills
 * the reply budget is charged as if the rest had missed.
 */

/**
 * How many objects a request can ask for before per-lookup billing
 * begins, and the most objects a reply to this node's by-hash query may hold.
 * Four times the honest peak, since a by-hash query asks for at most 4 hashes
 * of one type, so a peer that occasionally retries a hash never trips pricing.
 * Same value as `SHAMapInnerNode::kBranchFactor`; that's a coincidence, not a
 * requirement.
 */
static constexpr auto kFreeObjectsPerRequest = 16;

/**
 * Cost of one cache-hit lookup. The unit; everything else is a
 * multiple of this.
 */
static constexpr auto kCostPerLookupHit = 1;

/**
 * Cost of one node-store miss, in units of `kCostPerLookupHit`.
 *
 * A miss does a node store disk seek; a hit usually comes from cache.
 * The 8x ratio is an order-of-magnitude guess at the latency gap on
 * SSD-backed nodes, not a measured number. The math only requires this
 * to be at least 2 — any smaller and a full-miss request at the hard
 * cap wouldn't trip the drop threshold. 8 leaves headroom: if
 * `kDropThreshold` goes up or `kHardMaxReplyNodes` comes down, the
 * drop-on-attack property still holds without a code change.
 */
static constexpr auto kCostPerLookupMiss = 8;

/**
 * Size-band surcharges. Whichever band a request's size falls into,
 * its surcharge is added once on top of the per-lookup cost.
 *
 * The job of the surcharge is to make crossing a band edge feel like
 * a step, not a slope. With these values, the cost roughly doubles or triples at each cliff:
 *
 *     n=64: costs 48 => n=65 costs 149 (~3x jump)
 *     n=1024: costs 1108 => n=1025 costs 2009 (~2x jump)
 *
 * The 10x step between medium and large mirrors the ~16x step
 * between the band edges (64 -> 1024) so the cliff feels comparable
 * at both scales.
 */
static constexpr auto kCostBandSmall = 0;
static constexpr auto kCostBandMedium = 100;
static constexpr auto kCostBandLarge = 1000;

/**
 * How many hashes per type an honest peer asks for at a time.
 *
 * Matches the `4` passed to `neededStateHashes(4)` and
 * `neededTxHashes(4)` in `InboundLedger::getNeededHashes()`. Kept here
 * instead of imported from the ledger module so overlay stays
 * self-contained; if that `4` ever changes, update this in lockstep or
 * the band thresholds below will start charging honest peers.
 */
static constexpr auto kLegitHashesPerType = 4;

/**
 * Cutoffs that decide which size band a request falls into.
 *
 * A SHAMap inner node has 16 children; an honest peer asks for 4
 * hashes per type. So:
 *
 *   kBandSmallMax  = 4 * 16    =   64  // one inner node's worth
 *   kBandMediumMax = 4 * 16^2  = 1024  // a depth-2 subtree's worth
 *
 * A request up to 64 objects is small (no surcharge); up to 1024 is
 * medium; anything larger is large. The bounds are inclusive: a
 * request of exactly 64 is small, 65 is medium. Anything past 1024 is
 * well beyond what the honest sync path produces, so it's billed at
 * the large rate to drive attack-shaped traffic over the drop
 * threshold quickly.
 */
static constexpr auto kBandSmallMax = kLegitHashesPerType * SHAMapInnerNode::kBranchFactor;
static constexpr auto kBandMediumMax = kBandSmallMax * SHAMapInnerNode::kBranchFactor;

}  // namespace xrpl::tuning
