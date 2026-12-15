#pragma once

#include <xrpld/app/main/Application.h>
#include <xrpld/overlay/Peer.h>
#include <xrpld/overlay/PeerRequests.h>
#include <xrpld/overlay/detail/ProtocolMessage.h>

#include <xrpl/basics/base_uint.h>
#include <xrpl/beast/utility/Journal.h>

#include <google/protobuf/message.h>

#include <xrpl.pb.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <set>

namespace xrpl {

/**
 * Supports data retrieval by managing a set of peers.
 *
 * When desired data (such as a ledger or a transaction set)
 * is missing locally it can be obtained by querying connected
 * peers. This class manages common aspects of the retrieval.
 * Callers maintain the set by adding and removing peers depending
 * on whether the peers have useful information.
 *
 * The data is represented by its hash.
 */
class PeerSet
{
public:
    virtual ~PeerSet() = default;

    /**
     * Which peers addPeers() may add.
     */
    enum class Candidates {
        /**
         * Only peers for which hasItem is true.
         */
        WithItem,
        /**
         * Any peer, with hasItem only ranking them.
         */
        Any,
    };

    /**
     * Try add more peers
     * @param limit  number of peers to add
     * @param hasItem  callback that helps to select peers
     * @param candidates  whether hasItem filters the peers or only ranks them
     * @param onPeerAdded  callback called when a peer is added
     */
    virtual void
    addPeers(
        std::size_t limit,
        std::function<bool(std::shared_ptr<Peer> const&)> hasItem,
        Candidates candidates,
        std::function<void(std::shared_ptr<Peer> const&)> onPeerAdded) = 0;

    /**
     * send a message
     */
    template <typename MessageType>
    void
    sendRequest(MessageType const& message, std::shared_ptr<Peer> const& peer)
    {
        this->sendRequest(message, protocolMessageType(message), peer);
    }

    virtual void
    sendRequest(
        ::google::protobuf::Message const& message,
        protocol::MessageType type,
        std::shared_ptr<Peer> const& peer) = 0;

    /**
     * get the set of ids of previously added peers
     */
    [[nodiscard]] virtual std::set<Peer::ID> const&
    getPeerIds() const = 0;
};

class PeerSetBuilder
{
public:
    virtual ~PeerSetBuilder() = default;

    virtual std::unique_ptr<PeerSet>
    build() = 0;
};

std::unique_ptr<PeerSetBuilder>
makePeerSetBuilder(Application& app);

/**
 * Consumes one request for the ledger named `hash` made of `peer`, if one is
 * kept.
 *
 * @param peer The peer that sent data for it.
 * @param hash The ledger the data is for.
 * @return Whether the data answers a request made of `peer` that is still
 *         awaited. A reply to a request whose timeout ran out is not counted:
 *         a relay on an older release forwards ledger data addressed to one of
 *         its peers whoever sent it, so it need not have come from `peer`.
 */
[[nodiscard]] inline bool
consumeLedgerDataRequest(Peer& peer, UInt256 const& hash)
{
    return peer.takeLedgerDataRequest(hash) == PeerRequests<UInt256>::Answer::Awaited;
}

/**
 * Consumes one request for the transaction set named `hash` made of `peer`, if
 * one is kept.
 *
 * @param peer The peer that sent nodes of it.
 * @param hash The transaction set the nodes are for.
 * @return Whether the nodes answer a request made of `peer` that is still
 *         awaited, as for consumeLedgerDataRequest.
 */
[[nodiscard]] inline bool
consumeTxSetRequest(Peer& peer, UInt256 const& hash)
{
    return peer.takeTxSetRequest(hash) == PeerRequests<UInt256>::Answer::Awaited;
}

/**
 * The stream to log a problem with ledger or transaction set data on: `level`
 * if the data answers a request made of the peer that sent it, else debug, as
 * then the sender may only have relayed it.
 *
 * @param journal The journal to log on.
 * @param requested Whether the data answers a request made of its sender.
 * @param level The level for data that answers a request.
 * @return The stream.
 */
[[nodiscard]] inline beast::Journal::Stream
ledgerDataStream(
    beast::Journal const& journal,
    bool requested,
    beast::Severity level = beast::Severity::Warning)
{
    return journal.stream(requested ? level : beast::Severity::Debug);
}

/**
 * Sends a request for the ledger or transaction set named `hash`, recording
 * it on each peer it goes to (Peer::addTxSetRequest for a transaction set,
 * Peer::addLedgerDataRequest otherwise), so that a reply is known to answer a
 * request this node made.
 *
 * @param app The application, whose overlay finds the peers.
 * @param peerSet The peers to ask.
 * @param hash The ledger or transaction set asked for.
 * @param request The request.
 * @param peer The peer to ask, or null to ask every peer in `peerSet`.
 */
void
sendLedgerDataRequest(
    Application& app,
    PeerSet& peerSet,
    UInt256 const& hash,
    protocol::TMGetLedger const& request,
    std::shared_ptr<Peer> const& peer);

/**
 * Make a dummy PeerSet that does not do anything.
 * @note For the use case of InboundLedger in ApplicationImp::loadOldLedger(),
 *       where a real PeerSet is not needed.
 */
std::unique_ptr<PeerSet>
makeDummyPeerSet(Application& app);

}  // namespace xrpl
