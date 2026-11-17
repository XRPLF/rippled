#pragma once

#include <xrpld/overlay/Message.h>
#include <xrpld/overlay/PeerRequests.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/net/IPEndpoint.h>
#include <xrpl/json/json_value.h>
#include <xrpl/protocol/PublicKey.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace xrpl {

namespace resource {
class Charge;
}  // namespace resource

enum class ProtocolFeature {
    LedgerReplay,
    LedgerNodeDepth,
};

/**
 * Represents a peer connection in the overlay.
 */
class Peer
{
public:
    using Ptr = std::shared_ptr<Peer>;

    /**
     * Uniquely identifies a peer.
     * This can be stored in tables to find the peer later. Callers
     * can discover if the peer is no longer connected and make
     * adjustments as needed.
     */
    using ID = std::uint32_t;

    /**
     * What a TMGetObjectByHash request asks a peer for: the type and hash of an
     * object, or, for a fetch pack, otFETCH_PACK and the hash of the ledger the
     * request named.
     */
    using ObjectRequest = std::pair<protocol::TMGetObjectByHash::ObjectType, UInt256>;

    virtual ~Peer() = default;

    //
    // Network
    //

    virtual void
    send(std::shared_ptr<Message> const& m) = 0;

    /**
     * Queue a message this node passes on from another peer, unless the send queue holds too many
     * bytes. Unlike send(), it never closes the peer: traffic other peers make this node pass on
     * must not disconnect this one. Safe to call from any thread.
     *
     * @param m The message.
     * @return Whether the message was queued.
     */
    [[nodiscard]] virtual bool
    sendRelayed(std::shared_ptr<Message> const& m) = 0;

    /**
     * Whether the send queue holds too much to take on serving a request. Safe to call from any
     * thread.
     */
    [[nodiscard]] virtual bool
    isSendQueueBusy() const = 0;

    /**
     * Whether the send queue holds too many bytes to take on serving a request, whatever its
     * message count. Safe to call from any thread.
     */
    [[nodiscard]] virtual bool
    isSendQueueOverBytes() const = 0;

    [[nodiscard]] virtual beast::ip::Endpoint
    getRemoteAddress() const = 0;

    /**
     * Send aggregated transactions' hashes.
     */
    virtual void
    sendTxQueue() = 0;

    /**
     * Aggregate transaction's hash.
     */
    virtual void
    addTxQueue(UInt256 const&) = 0;

    /**
     * Remove hash from the transactions' hashes queue.
     */
    virtual void
    removeTxQueue(UInt256 const&) = 0;

    /**
     * Adjust this peer's load balance based on the type of load imposed.
     */
    virtual void
    charge(resource::Charge const& fee, std::string const& context) = 0;

    //
    // Identity
    //

    [[nodiscard]] virtual ID
    id() const = 0;

    /**
     * Returns `true` if this connection is a member of the cluster.
     */
    [[nodiscard]] virtual bool
    cluster() const = 0;

    [[nodiscard]] virtual bool
    isHighLatency() const = 0;

    [[nodiscard]] virtual int
    getScore(bool) const = 0;

    [[nodiscard]] virtual PublicKey const&
    getNodePublic() const = 0;

    virtual json::Value
    json() = 0;

    [[nodiscard]] virtual bool
    supportsFeature(ProtocolFeature f) const = 0;

    [[nodiscard]] virtual std::optional<std::size_t>
    publisherListSequence(PublicKey const&) const = 0;

    virtual void
    setPublisherListSequence(PublicKey const&, std::size_t const) = 0;

    [[nodiscard]] virtual std::string const&
    fingerprint() const = 0;
    //
    // Ledger
    //

    [[nodiscard]] virtual UInt256
    getClosedLedgerHash() const = 0;
    [[nodiscard]] virtual bool
    hasLedger(UInt256 const& hash, std::uint32_t seq) const = 0;
    virtual void
    ledgerRange(std::uint32_t& minSeq, std::uint32_t& maxSeq) const = 0;
    [[nodiscard]] virtual bool
    hasTxSet(UInt256 const& hash) const = 0;
    virtual void
    cycleStatus() = 0;
    virtual bool
    hasRange(std::uint32_t uMin, std::uint32_t uMax) = 0;

    /**
     * Records that this peer was asked for each of `requests`, so its reply
     * holding them is accepted. Asking again for something still kept allows
     * one more reply to hold it.
     *
     * @param requests What was asked for.
     */
    virtual void
    addObjectRequests(std::span<ObjectRequest const> requests) = 0;

    /**
     * Records that this peer was asked for `request`.
     *
     * @param request What was asked for.
     */
    void
    addObjectRequest(ObjectRequest const& request)
    {
        addObjectRequests(std::span{&request, 1});
    }

    /**
     * Records that this peer was asked for data of a ledger, so its reply is
     * known to answer a request, which decides whether it is asked for more. At
     * most `tuning::kMaxAwaitedRepliesPerHash` replies are allowed for one.
     *
     * @param ledgerHash The ledger asked about.
     */
    virtual void
    addLedgerDataRequest(UInt256 const& ledgerHash) = 0;

    /**
     * Consumes one request for data of a ledger, if this peer was asked for it.
     *
     * @param ledgerHash The ledger the reply is for.
     * @return What the reply answers.
     */
    [[nodiscard]] virtual PeerRequests<UInt256>::Answer
    takeLedgerDataRequest(UInt256 const& ledgerHash) = 0;

    /**
     * Records that this peer was asked for nodes of a transaction set, kept
     * apart from ledger requests so data for a ledger cannot answer one. At
     * most `tuning::kMaxAwaitedRepliesPerHash` replies are allowed for one.
     *
     * @param setHash The transaction set asked about.
     */
    virtual void
    addTxSetRequest(UInt256 const& setHash) = 0;

    /**
     * Consumes one request for nodes of a transaction set, if this peer was
     * asked for it.
     *
     * @param setHash The transaction set the reply is for.
     * @return What the reply answers.
     */
    [[nodiscard]] virtual PeerRequests<UInt256>::Answer
    takeTxSetRequest(UInt256 const& setHash) = 0;

    [[nodiscard]] virtual bool
    compressionEnabled() const = 0;

    [[nodiscard]] virtual bool
    txReduceRelayEnabled() const = 0;
};

}  // namespace xrpl
